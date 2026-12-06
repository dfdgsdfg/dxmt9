---
type: "Spec"
title: "Render Provider Policy Spec"
description: "Typed policy registry for renderer, scheduling, encoding, submission, and presentation lanes."
tags: [specs, backend, render-provider, policy, spec]
---

# Render Provider Policy Spec

## 1. Ownership

Provider configuration is a composition of domain-owned typed values, not one
flat bag of booleans:

```text
RenderProviderConfig {
  RendererPolicy renderer
  ProducerReplayPolicy producerReplay
  EncodeExecutionProvider encodeExecution
  SubmissionPolicy submission
  BindingPolicy binding
  FfpExecutionPolicy ffp
  PresentPolicy present
}
```

Each owner resolves its value once at the narrowest valid lifetime. Backend,
producer replay, and renderer feature selection are process/device scoped;
encode execution and submission policy are queue scoped; binding and FFP
selection may fall back per pass after queue-cached capability resolution;
Presenter owns acquire and boundary policy. Hot draw code consumes resolved
values and never reparses the process environment.

## 2. Current Provider Registry

`StableProvider` means the mode name and rollback contract are durable. It does
not mean the mode is the current default or that implementation/evidence is
complete.

| Axis | Modes | Policy / implementation | Current activation | Owner |
|---|---|---|---|---|
| Renderer backend | `traditional`, `framegraph` | Stable / implemented | `framegraph` default; `traditional` fallback | `R-BACK-31.1` |
| Compatibility profile | `strict`, `progressive`, `aggressive` | Stable; strict/progressive implemented, aggressive planned | `progressive` default | `R-BACK-40.*` |
| Semantic features | `passcoalesce`, `dce`, `memoryless`, `objectschedule`, `mesh`, `gpudriven`, `bindless` | Stable names; passcoalesce/dce implemented, remaining modes planned | passcoalesce default; dce opt-in; remaining unavailable | `R-BACK-31.3`–`31.4` |
| Renderer fallback | `allow`, `strict` | Stable / planned | allow specified default, selector not implemented | `R-BACK-31.5`, `R-BACK-31.8` |
| Direct wire execution lane | `serial`, `direct-wire` | serial stable; direct-wire ExperimentalCandidate / implemented | serial default; exact `DXMT9_EXECUTION_LANE=direct-wire` opt-in, immutable per upper Device | `R-BACK-45.1`–`45.14` |
| Producer replay | `inline`, `offloaded` | Stable / implemented | offloaded default; inline rollback | `R-BACK-2.51` |
| Opaque-depth index locality | original order, conservative LRU32 reorder | Stable fallback; reorder is bounded opt-in | original order default; `DXMT9_OPTIMIZE_OPAQUE_DEPTH_INDEX_CACHE=1` enables the reorder only for stable sources at ≥256 primitives, with whole-candidate frontier/work budgets and fail-open fallback | `R-BACK-2.51`, `R-BACK-42.8`–`42.11` |
| Encode execution | `serial-final-slot-thread`, `serial-direct`, `long-session-direct`, `parallel-compact-soa` | serial-final-slot-thread stable/current; fused serial-direct and long-session-direct optional/experimental; parallel compact-SoA experimental | serial-final-slot-thread is the current default; fused and parallel candidates remain opt-in | `R-BACK-42.13`–`42.18`, `R-BACK-2.66` |
| Submission grain | `off`, `per-render-pass` | Stable / implemented | per-render-pass default with cap 4; off rollback | `R-BACK-2.29`–`2.34` |
| Binding representation | Stage 1 direct, Stage 2 constants, Stage 2b direct-cbuf, Stage 2 resource-array | Stable / implemented with capability fallback | Stage 2b automatic on Apple3+/Tier2; Stage 1 fallback; resource-array opt-in | `R-BACK-12.22`–`12.26` |
| FFP execution | `portable`, `tile-auto` | portable stable / implemented; tile-auto candidate / correctness-blocked | tile-auto resolves to portable | `R-BACK-13.*` |
| Present acquire | `sync`, `pre-acquire`, `sync-on-submit`, `async` | Stable / implemented | sync default | `R-BACK-6.11`, Presenter |
| Present boundary | `default`, `after-acquire`, `completion`, `present-completion` | Stable / implemented | present-completion default | `R-BACK-6.12`, Presenter |
| Drawable storage | general drawable, framebuffer-only drawable | Stable / implemented | general default; framebuffer-only opt-in | `R-CORE-WSI-6.1`–`6.2` |

The existing `DXMT9_CPU_READY_TAPE`, `DXMT9_RENDER_PARTITION_MODE`, and Metal 4
segmentation controls describe current implementation experiments and migration
surfaces. They are not three independently composable future provider axes.
The planned canonical queue selector is
`DXMT9_RENDER_EXECUTION_MODE=serial-final-slot-thread|serial-direct|long-session-direct|parallel-compact-soa`;
it remains absent from the runtime and environment-variable registry until the
exclusive resolver is implemented.

### 2.1 Encode execution providers

Exactly one provider owns a queue. There is no supported hybrid such as a
long-session parent that opportunistically creates parallel children, and no
per-pass automatic provider search.

| Provider | Source consumption | Queue representation | Status |
|---|---|---|---|
| `SerialFinalSlotThread` | immutable semantic source plus transactional replay state | Replay/materialization worker constructs one final `ChunkSlot`; dedicated encode thread consumes the Ready source | stable/current; carrier-free final-slot closure and evidence in progress |
| `SerialDirectCursor` | immutable semantic source plus transactional replay state | one Unix worker performs Replay and direct Metal emission; no complete draw SoA or downstream encode queue | optional future topology; implementation/promotion open |
| `LongSessionDirectCursor` | the same direct cursor | the same fused replay/encode worker plus session-owned Metal encoder/lifetime state | experimental |
| `ExplicitParallelCompactSoA` | Replay worker until a complete sealed-pass certificate and economic gate accept | pass-local compact indexed SoA handed to a dedicated encode coordinator and bounded children | experimental |

The compact parallel representation is conceptually:

```text
CompactIndexedPassSoA {
  DrawColumns[]
  StateIndex[]
  UniformIndex[]
  ResourceSetIndex[]
  UniqueStateTable[]
  UniqueUniformTable[]
  UniqueResourceSetTable[]
  ChildFirstDrawSnapshot[]
  SourceQualifiedLocator[]
}
```

The index columns and unique tables are sized by a bounded count/dedup pass and
exist only for the accepted logical pass. They are not a queue-wide expanded
SoA and may not repeat complete state, uniform, or resource sets for every draw.
An ineligible pass remains on the selected parallel provider's pre-effect
direct-serial branch; it does not activate another queue provider.

Thread topology is likewise exclusive:

```text
SerialFinalSlotThread
PE producer -> Replay/materialization worker -> final ChunkSlot -> encode thread -> Metal

SerialDirectCursor
PE producer -> Unix replay/encode worker -> Metal

LongSessionDirectCursor
PE producer -> Unix replay/encode worker (session retained) -> Metal

ExplicitParallelCompactSoA
PE producer -> Replay/materialization worker -> compact pass SoA
            -> encode coordinator -> bounded child workers -> Metal
```

`SerialFinalSlotThread` starts the existing downstream command-queue encode
thread. Its Replay worker remains the sole final-slot materialization owner and
publishes a complete immutable source before the encode thread performs Metal
effects. The optional fused direct modes do not start that downstream encode
thread; their Replay worker becomes the sole serial Metal-effect owner. The PE
producer remains separate so source `N+1` can overlap Replay/materialization or
Replay/encode of source `N`. Finish and completion workers remain queue
infrastructure and are not counted as encode workers.

### 2.2 Direct wire execution selection

`DXMT9_EXECUTION_LANE` is independent of renderer backend selection and immutable
per upper Device. Absent, empty, `serial`, `0`, `off`, `false`, and unknown
values select `SerialFinalSlotThread`. Only exact `direct-wire` selects
`DirectWireEncode`. Tape capture, CPU-ready Tape, render tracing, and
non-identity partition execution fail closed to serial before queue creation.
FrameGraph backend defaults do not imply a conflict: direct execution bypasses
its ChunkSlot/DAG optimizers without implicitly activating semantic features.
There is no hybrid or mid-chunk fallback.

Direct devices register queue-keyed retained shader/declaration, locked
index-type/texture-LOD, query-issue, and Present descriptor adapters. Wire chunks
and staged Managed mutations share one Encode FIFO and drain fence; no
ReplayOffloadWorker is constructed. Reset drains first and requests a
worker-owned encoder reset before the next item. Teardown drains before adapter
unregistration and slab destruction. The bridge ABI remains V2.

This is default-OFF `ExperimentalCandidate` implementation, not promotion:
T15/T16 GPU parity and T17/T18 supervised wild/ABBA gates remain open.

### 2.3 Experimental candidates

These lanes are implemented, partial, or production-shaped plans, but are not
compatibility promises:

| Candidate | Stable fallback | Promotion requirement |
|---|---|---|
| immutable query replay receipt | global replay drain + core poll | admission/completion identity, retained snapshot/native binding, GPU result/readback, wild correctness and non-regression (`R-CORE-11.5(f)`) |
| `long-session-direct` | `serial-final-slot-thread` | EncodeSession correctness/progress/completion proof, non-increasing CB/pass/tile locality, and end-to-end benefit |
| `parallel-compact-soa` | `serial-final-slot-thread` | sealed-pass safety, compact materialization economy, Metal equality, and an encode-bound workload benefit |
| `per-n-records` mid-chunk commit | `off` or `per-render-pass` | production shape and locality evidence |
| deferred present-completion boundary | present-completion | pass-streaming, ordered completion, visual, latency, and locality gates |
| PE inline-constant delta | standalone constant records | renewed workload evidence above the noise gate |
| native Metal base-vertex submission | index/offset adjustment | draw/readback equivalence plus target-workload CPU/GPU benefit |
| opaque-depth extended scope | conservative opaque-depth predicate | image and Xcode invocation proof across target workloads |
| compatible indexed-draw merge | unmerged draws | visual, query-attribution, and cache-benefit evidence |
| screen-blend index cache | original primitive order | explicit tolerance policy and semantic image proof |
| large indexed-draw split | one draw | workload benefit with command-count and locality conservation |
| StretchRect chunk split | unsplit ordered chunk | surface-op ordering, submission-locality, and workload evidence |
| aggressive color/depth DontCare | conservative Store proof | cross-frame resource-liveness and device-backed equality |
| CAMetalLayer display-sync opt-in | minimum-duration scheduling | interval correctness, compositor behavior, and latency evidence |
| unused-varying trim | full VSOut | new evidence that justifies reopening the rejected GT1 result |
| tile-auto FFP | portable FFP | partial/overlap/multi-draw equality, coverage/prior-colour implementation, then workload benefit |

`DXMT9_ARGBUF_RESOURCE_ARRAY` is a stable opt-in provider mode. The
`DXMT9_TILE_FFP=auto` spelling is retained but currently resolves to portable;
it is a correctness-blocked candidate, not a usable opt-in provider.
`DXMT9_TILE_FFP=force` is diagnostic only.

### 2.4 Diagnostic and retired surfaces

The 2026-09-17 implementation consolidation retires four runtime selectors:

| Retired selector | Sole implementation / removal reason |
|---|---|
| `DXMT9_REPLAY_PRECISE_UNIFORM_INVALIDATION` | Known-setter dependency refinement is unconditional; broad mutation, StateBlock and reset stay conservative. Serial rebuild comparison remains test-only. |
| `DXMT9_LOCK_SCOPE_REFINEMENT` | Arena-serialized range upload, bounded captured-backing batches and pre-lock immutable preparation are unconditional under `R-BACK-SYNC-1`–`5`. |
| `DXMT9_PREFETCH_UNPUBLISHED_SLOT_PSO` | Remove the unpublished synchronous placement hypothesis; retain ordinary sealed encode-slot prefetch. Historical H58 moved work onto the supplying thread without establishing overlap. |
| `DXMT9_ARGBUF_CBUF_CONTENT_HASH` | Remove the optional second uploaded-byte hash; authoritative payload/category identities remain unchanged. |

This is a structural acceptance and retirement decision, not an FPS promotion
result. Query END coalescing, Tape/headroom, segmented transport, inline
constants and independent parallel/resource-array providers are not classified
as obsolete by this change. Their domain-specific evidence and policy remain
separate; enabling all selectors is not consolidation.

Correctness-invalid state overrides, draw filters, geometry mutation probes,
attachment-view suppression, capture/dump controls, measurement-only counters,
and `DXMT9_*PROBE*` selectors are `DiagnosticProbe`. They are deliberately
excluded from the provider matrix.

Selectors listed in a rules file's retired section are `Retired`; their source
resolver and runtime lane are absent. Historical experiment documents may keep
their names, but launchers and new specs must not treat them as available.

Operational cache controls (`DXMT9_PREWARM`, archive size, cache directory, and
PSO compile-thread count) are supported runtime policies but not render-provider
axes because they must not alter the Metal command stream. Automatic resource
allocation choices such as `MTLHeap` pooling are capability implementation
details unless a future requirement exposes a selectable provider mode.

## 3. Composition Rules

- Semantic features operate above encode execution. `dce` or `passcoalesce`
  must not be implied by direct cursor, session lifetime, or parallelism.
- Producer offload does not select an encode provider, but every serial
  topology requires Unix offload so the PE/game thread never becomes the Metal
  owner. `SerialFinalSlotThread` keeps Replay/materialization on the Replay
  worker and performs Metal effects on the dedicated encode thread. The
  optional fused direct topologies perform both on the Replay worker. Inline
  replay rollback therefore remains a compatibility implementation path, not a
  valid topology for either serial provider.
- The existing offloaded-replay to conservative opaque-depth index-locality
  default is an explicit `R-BACK-2.51` coupling, not a general permission for
  provider selectors to enable unrelated optimizers.
- Long-session, parallel-child execution, and Metal 4 segmentation are not
  composable provider features. A future provider that deliberately combines
  them requires a new named mode and its own proof/economy contract.
- Binding and tile-FFP selection may fall back per pass without changing source,
  partition, completion, or Present policy.
- Present policy controls drawable acquisition and frame-latency backpressure;
  it must not change render-command meaning or source completion ownership.

## 4. Resolution and Observability

Every stable axis records the requested value, resolved value, resolution scope,
capability/default/alias fallback reason, and mode-specific work counts. Startup
logging is bounded to one record per resolved owner. Perf snapshots use typed
mode identifiers or bounded counters rather than copying environment strings
through the hot path.

An invalid stable selector resolves to its documented fallback and warns once.
An unavailable planned mode must not half-enable; backend construction or the
owning pass falls back atomically according to its domain contract.

## 5. Verification Mapping

| Contract | Current evidence / gap |
|---|---|
| Renderer backend/profile/features | backend factory and FrameGraph native specs; aggressive and planned features remain unavailable |
| Producer replay | offload and byte-identity native variants; provider-style canonical resolver naming remains optional cleanup |
| Encode execution provider | `R-BACK-42.13`–`42.18` and `R-BACK-2.66`; current stable topology keeps Replay/materialization and the dedicated encode thread separate, while fused direct execution remains optional; exclusive resolver, placement matrix, full final-slot differential, and provider evidence are incomplete |
| Submission grain | mid-chunk policy and TLA evidence; `per-n-records` production evidence missing |
| Binding representation | argbuf selector/MSL/populator and shader-runner readback evidence; resource-array performance gate missing |
| FFP execution | tile selector/MSL/readback equality; workload promotion evidence missing |
| Present policy | acquire and boundary pure resolver matrix specs; canonical single-selector migration and deferred promotion evidence missing |
| Classification audit | missing automated audit that every mutating runtime selector is registered or explicitly diagnostic/retired |
