---
type: "Spec"
title: "Verification Specification"
description: "Bounded models, temporal controls, generated implementation checks and cost-guided discovery."
tags: [specs, verification, spec]
---

# Verification Specification

## Architecture and ownership

DirectWireEncode on Metal 4 is the sole execution architecture.

PE owns recording and StateBlock semantics, unix ingress owns validation and
capture, the bounded FIFO owns ordering, Encode owns Metal 4/state, and
GPU/Finish owns sequence completion/reclaim. Presenter and tracing retain their
independent protocol models.

## First-Class Verification Architecture (`R-VERIF-41`)

Target topology separates normative documentation, executable formal models,
reflected production code, domain-scoped tests, cross-cutting verification
generators, and wild experiments into a strict acyclic flow orchestrated by a
thin `.mise.toml` + `scripts/verify/` facade.

```mermaid
flowchart TD
    SPECS["specs/ (pure Markdown: meta + domain contracts)"]
    FORMAL["formal/ (MANIFEST.toml, lean/, tla/, generator/, prove.py)"]
    SRC["src/ (generated/ + @formal-binding pure kernels + runtime)"]
    TESTS_DOM["tests/native/&lt;domain&gt;/ (unit, domain PBT, GPU oracles)"]
    TESTS_VER["tests/verification/ (generators, property, fuzz, hunt)"]
    WILD["experiments/ (8-stage wild app harness)"]
    ORCH[".mise.toml (verify:*) + scripts/verify/ (thin facade)"]

    SPECS --> FORMAL
    FORMAL -->|"generator/ -> generated/"| SRC
    FORMAL -->|"Oracles/ + TLC traces"| TESTS_VER
    SRC --> TESTS_DOM
    SRC --> TESTS_VER
    SRC --> WILD
    ORCH -.->|"delegates"| FORMAL
    ORCH -.->|"delegates"| TESTS_DOM
    ORCH -.->|"delegates"| TESTS_VER
    ORCH -.->|"delegates"| WILD
```

### Generating-source separation

| Generation class | Canonical source | Generated output | Rationale |
|---|---|---|---|
| Formal-to-code reflection (Lean 4 → C++23 `constexpr`) | `formal/generator/` + `formal/lean/Generator/` | `src/d3d9/wire/generated/`, `src/dxmt9/metal_base/generated/`, `src/dxmt9/shader/generated/` | `src/` MUST NOT depend on `tests/`; layer-scoped `generated/` preserves PE/Unix/Metal include boundaries |
| Transitional C++ → TLA+ tables | `formal/generator/` | `formal/tla/generated/` | Reverse-extracted helpers stay isolated until replaced by formal-first generation |
| Verification seeds & workload profiles | `tests/verification/seeds/` | Reviewed `profiles/`, runtime valid/schedule seed builders, `dxmt9-v1` replay traces, scenario-hit matrices | Pure verification seeds never enter production binaries (distinct from `formal/generator/`) |
| Executable Lean oracle vs. property/differential driver | Oracle: `formal/lean/Oracles/`; Driver: `tests/verification/property/` | `dxmt9-*-lean-oracle` binaries consumed by C++ differential specs and valid-grammar C ABI PBT | Oracles import Lean proofs directly; drivers live with test code |
| Adversarial fuzzing & cost/temporal hunting | `tests/verification/fuzz/`, `tests/verification/hunt/` | Crash/rejection findings, cost/schedule witnesses, promoted `seeds/` | Keeps malformed-input fuzzing separate from valid-grammar PBT and worst-case search |
| Wine bridge C ABI codegen | `scripts/codegen/` (`include/dxmt9/device_c.h`) | `build*/dxmt9_*bridge*.generated.*` | C ABI contract codegen, distinct from formal proofs |

### Formal-to-verification role & placement matrix

| Layer | Input class | Oracle / invariant | Key artifacts | Placement rule |
|---|---|---|---|---|
| **Proven** (`formal/lean/`) | Symbolic / unbounded | Core-only Lean 4 theorems (`Sem_Metal(Translate(x)) = Lift(Sem_D3D9(x))`) | `Dxmt9/`, `Oracles/`, `Generator/` → `src/*/generated/` | Mathematical invariants & finite total reflection tables |
| **Temporal** (`formal/tla/`) | Bounded interleavings | TLC safety, weak-fair progress, named negative controls | `tla/<domain>/`, `tla/generated/` | Concurrency, wakeups, seq-ID waterlines, liveness |
| **Seeds** (`tests/verification/seeds/`) | Reviewed app profiles & formal action alphabets | Valid vs. malformed separation, `require_hits!` coverage, provenance SHA-256 pins | `profiles/` (`PROVENANCE.json`, `BENCHMARKS.json`), seed/schedule builders, `workload_shape.py` | Verification input seeds & profiles (never inside `formal/generator/` or `src/`; `fuzz/seeds/` stays `MANIFEST.toml`-bound promoted counterexamples) |
| **Property** (`tests/verification/property/`) vs. domain PBT | Valid-grammar states & histories | Executable Lean oracle, serial reference, `@formal-binding` invariants, optional lightweight Z3 | Differential specs, valid-grammar C ABI PBT (`direct_state`, `direct_encoder`, `pass_store_elision`, `query_lifecycle`), TLC projection replays, opt-in Ephyra + lightweight Z3 IR/key checks | Single-domain pure header → `tests/native/<domain>/*_prop_spec.cpp`; Lean oracle / cross-domain C ABI → `tests/verification/property/` |
| **Fuzz** (`tests/verification/fuzz/`) | Malformed / adversarial bytes & handles | Pre-effect rejection, zero published side effects, memory/sanitizer safety | Mutation fuzzers (`v2_validator`), coverage feedback, promoted `seeds/`, `MANIFEST.toml` | Invalid inputs, crash/UB resistance, graduation receipts |
| **Hunt** (`tests/verification/hunt/`) | Legal, high-cost histories & delayed schedules | Semantic oracle + paired cost delta / work-unit bounds | Cost/temporal search drivers, capture shape comparison, stress seeds | Worst-case valid amplification candidates for clean `dxmt9-bench` timing |

### Meta-spec vs. domain-owned formal specs

`specs/verification/` owns verification meta-specs only (`R-VERIF-41.1`). All
domain formal contracts live in their owning domain directory: legacy
relocated `R-VERIF-*` IDs remain unchanged, while all new formal obligations
use the independent **`F-<DOMAIN>-<N>.<M>`** prefix (orthogonal to functional
`R-*` requirements and meta `R-VERIF-*` rules):

| Domain Formal Scope | Owning Spec Domain |
|---|---|
| `R-VERIF-2.*`, `R-VERIF-3.*`, `R-VERIF-10.*` (5 ring families), `R-VERIF-13.*` (unbounded lifetime/ABA) | [specs/backend/memory-lifetime/](../backend/memory-lifetime/requirements.md) |
| `F-WSI-1.*` (adapter selection & quiescent surface lifecycle), `R-VERIF-3.5` (`WireObjectRegistry`) | [specs/winemetal/](../winemetal/requirements.md) & [specs/d3d9/wsi/](../d3d9/wsi/requirements.md) |
| `F-BACK-2.*` (indexed draw bounds & instancing), `F-BACK-5.*` (flat opcode codec round-trip/WoW64 framing & mid-chunk multi-CB split refinement), `R-VERIF-4.*`, `R-VERIF-7.*`, `R-VERIF-11.*` (state/binding shadow, PSO memo, dirty masks) | [specs/backend/direct-wire-encode/](../backend/direct-wire-encode/requirements.md) |
| `R-VERIF-12.*` (pass elision, cross-chunk DAG, TBDR fusion & barriers) | [specs/backend/pass-lowering/](../backend/pass-lowering/requirements.md) |
| `F-BACK-1.*` (MRT blend/PSO key), `F-BACK-3.*` (texture promotion lattice, present ADT, heap reclaim), `F-BACK-4.*` (dual-path PSO key non-interference & archive isolation), `R-VERIF-18`, `23`, `24`, `33`, `38` | [specs/backend/](../backend/requirements.md) & [specs/backend/surface-ops/](../backend/surface-ops/requirements.md) |
| `F-QUERY-1.*` (query API FSM, `GetDataSize`, `GetData` return classification), `R-VERIF-5.*`, `R-VERIF-14.*` (query seq-ID, receipts, occlusion, stall-kick) | [specs/d3d9/queries/](../d3d9/queries/requirements.md) |
| `F-REC-1.*` (`DrawSnapshotCache` non-interference & UP post-draw stream reset isolation), `R-VERIF-15.*` (V2 chunk validation) & PE recorder/StateBlock TLA+ | [specs/d3d9/recorder/](../d3d9/recorder/requirements.md) |
| `F-SHADER-1.*` (ALU/`MOVA` parity), `F-SHADER-2.*` (D3DBC validator & tex-sample/derivative parity), `R-VERIF-16`, `19`, `26`–`28`, `31`–`32`, `36`–`37` | [specs/d3d9/shader/](../d3d9/shader/requirements.md) |
| `F-CAPS-1.*` (factory/caps cross-consistency algebra), `R-VERIF-20`, `34`, `35` (formats/swizzle/locks, layout/sub-rects, caps/MSAA) | [specs/d3d9/formats/](../d3d9/formats/requirements.md) & [specs/d3d9/caps/](../d3d9/caps/requirements.md) |
| `F-CORE-1.*` (resource creation), `F-CORE-2.*` (device/scene FSM & reset drain), `F-CORE-3.*` (COM dual refcount/ownership & VRAM conservation), `F-CORE-4.*` (SWVP↔GPU refinement & `HRESULT` fail-closed), `R-VERIF-25`, `29`, `30`, `40` | [specs/d3d9/](../d3d9/requirements.md) |
| `R-VERIF-39` (`PresentParameters`/`ResetEx`) & Present/WSI TLA+ | [specs/d3d9/wsi/](../d3d9/wsi/requirements.md) |
| `F-CFG-1.*` (five-tier option-override monoid, namespace partition & snapshot immutability) | [specs/configuration/](../configuration/requirements.md) |
| `F-TRACE-1.*` (observer non-interference, causality monotonicity & retention conservation) & Tracing TLA+ models (`Tracing*`) | [specs/tracing/](../tracing/requirements.md) |
| `§1`, `§6`, `§8`, `§9`, `§10` (`R-VERIF-41`), `§11` (`R-VERIF-17`, `21`, `22`) | Remains in `specs/verification/` (meta-spec) |

### Thin orchestration surface (no top-level `harness/`)

Each pillar owns its runner (`formal/prove.py` & `formal/generator/`, Meson
suites & `tests/verification/`, and `experiments/` with
`specs/experiments/harness/`). `.mise.toml` (`mise run verify:*`) calls the
thin `scripts/verify/` facade backed by `formal/MANIFEST.toml`:

| Command | Delegates to | Responsibility |
|---|---|---|
| `verify:plan` | `scripts/verify/` | Derive minimal proofs, `generated/` checks, tests, and GPU oracles from `git diff` + `@formal-binding` |
| `verify:prove` | `formal/prove.py` | Lean 4 build/axiom audit + TLC safety/progress/negative controls (`--strict` forbids `exit 77`) |
| `verify:generate` | `formal/generator/` | Regenerate (`--write`) or drift-check (`--check`) `src/*/generated/` and `formal/tla/generated/` |
| `verify:bind` | `tests/verification/{property,fuzz}/` | Run Lean↔C++ differential specs, valid-grammar PBT, TLC projection replays, and fuzz smokes |
| `verify:hunt` | `tests/verification/hunt/` | Run cost/temporal hunts, workload-shape checks, and seed-graduation audits |
| `verify:unit` / `gpu` / `conformance` / `wild` | Meson / `tests/` / `experiments/` | Traditional test tiers and supervised wild runs |
| `verify:gate` | All above in ladder order | Run `pr`/`merge`/`release` gate and emit a normalized Verification Receipt JSON |
| `verify:matrix` | `scripts/verify/` | Print `R-* <-> formal <-> generated <-> tests <-> wild` coverage and orphan/gap report |

### Current-to-target migration path map

Until Phase 1–4 migrations land (tracked in [gap.md](gap.md)), continue using
the current staging paths:

| Current staging path | Target path (`R-VERIF-41`) |
|---|---|
| `specs/verification/lean/` | `formal/lean/` (`Dxmt9/`, `Oracles/`, `Generator/`) |
| `specs/verification/tla/` | `formal/tla/<domain>/` and `formal/tla/generated/` |
| `scripts/check/verify_lean_*.sh`, `scripts/check/verify_tla.sh` | `formal/prove.py` (wrapped during transition) |
| `scripts/codegen/gen_lean_semantics_tables.sh`, `scripts/codegen/gen_pe_*.py` | `formal/generator/` |
| `src/d3d9/wire/*.generated.hpp` | `src/d3d9/wire/generated/*.generated.hpp` |
| `src/dxmt9/{metal_base,shader}/*.generated.hpp` | `src/dxmt9/{metal_base,shader}/generated/*.generated.hpp` |
| `tests/native/metal/*_lean_differential_prop_spec.cpp` | `tests/verification/property/` |
| `tests/ephyra/` | `tests/verification/fuzz/` (opt-in Ephyra Cargo crate, C ABI adapters, `MANIFEST.toml`, `seeds/`) |
| `scripts/run_suites/hunt_{ephyra,temporal}.py`, `agents/skills/workload-hunt/assets/` | `tests/verification/hunt/` (drivers/monitors) and `tests/verification/seeds/` (+ `profiles/`) |
| *(none — ad-hoc commands)* | `.mise.toml` (`verify:*`) + `scripts/verify/` |

## Temporal evidence

For [R-VERIF-6.8 and 6.9](requirements.md#6-verification-evidence), map each
trigger and terminal effect to the same operation, generation and owner.
Model a handoff only where production can yield or another owner can act.
Keep the submitted prefix, completed work and observed result distinct.
Check the trigger is reachable and that the intended control can strand it.

| Claim about a query | Evidence and limit |
|---|---|
| Safety at every transition | [Safety config](../../formal/tla/queries/PeQuerySubmissionHints.cfg) checks `CoverageSound` and `NoEarlyResult`. A rejected hint cannot cover a pending FLUSH, and success requires readiness |
| Progress of one pending FLUSH | [Progress config](../../formal/tla/queries/PeQuerySubmissionHints.progress.cfg) checks `FlushProgress` under weak fairness of Submit, Complete and Read. Reset or a superseding issue cancels that obligation |
| Sensitivity to a lost request | With `SuppressFlush`, the [safety control](../../formal/tla/queries/PeQuerySubmissionHints.suppress-flush.counterexample.cfg) violates `CoverageSound`. The [temporal control](../../formal/tla/queries/PeQuerySubmissionHints.lost-progress.counterexample.cfg) violates `FlushProgress` when a polled request remains in Open forever with `covered = TRUE` |
| Production binding | [Scheduled queries](../../tests/native/pe/query_schedule_helper.hpp) use the PE history, group budget, FLUSH predicate and occlusion readiness. The [event monitor](../../tests/verification/hunt/query_monitor.py) compares each transition with an ordered reference. Real polling and public results require the [PE fixtures](../d3d9/queries/spec.md) |

The [temporal campaign](../../tests/verification/fuzz/README.md#search-temporal-schedules)
binds `CoverageSound`, `NoEarlyResult`, `FlushProgress` and `CutAfterEnd` to
positive configurations and named negative controls. With TLC enabled, each
supported counterexample is projected onto the tracked issue and checked
against the native mutant. Projection compares phase, coverage, polling and
GPU readiness. It does not reproduce every model policy or prove fairness in
the runtime. Unsupported traces fail the import.

For a counterexample, check that its schedule is feasible in the current
implementation. Reproduce a code defect with controlled actions. For an
abstraction error, document the production evidence and recheck both
configurations. Retain the model and config identities, TLC version,
bounds, source revision including local changes, outcome and trace location.
Revisit this mapping whenever code, ownership or synchronization changes.

## Generated implementation checks

The [test matrix](../tests/spec.md#evidence-selection) applies to both native
properties and opt-in campaigns. The [registry](../../tests/verification/fuzz/MANIFEST.toml)
maps targets to C ABI entries, requirements, model names and exclusions.
The [local Rust drivers](../../tests/verification/fuzz/README.md) use deterministic
generation. LLVM reports inform manual improvements. The upstream pin alone
does not establish coverage-guided evolution.

| Boundary | Existing observation | Separate claim |
|---|---|---|
| `v2_wire_validator` | Generated valid and malformed bytes, rejection and output spans | Input length cannot reveal internal scan complexity |
| `direct_state_differential` | `tests/verification/fuzz/direct_state_abi.cpp` compares `Session::apply` effects against required dirty domains. `tests/native/metal/direct_wire_state_spec.cpp` pins color-write and alpha reference in `transitions` | Check isolated mutations after a clean draw. A batch can mask a missing dirty bit |
| `direct-encoder` | `benchmarks/direct_wire_reference.hpp` supplies `FakeMetalBackendOps` and `SerialReferenceOracle` for the same stream | Symbolic attachment contents need a Metal oracle for pixel claims |
| `query-lifecycle` | `tests/verification/fuzz/query_lifecycle_abi.cpp` exercises `OcclusionResult` and waterlines | PE hint and submission decisions belong to `PeQueryStallTracker` and `PeOcclusionHintBudget` |

### Optional Ephyra + lightweight Z3 IR and cache-key validation (`R-VERIF-6.5`, `R-VERIF-8.14`)

dxmt9 intentionally does not introduce a standalone general-purpose SMT or
deductive-solver formal pillar (Lean 4 and TLA+/TLC own `formal/`), nor does
it adopt heavyweight upstream LLVM **Alive2 (`alive-tv`)** (Apple AIR dialect
mismatch, FP SMT timeouts, and LLVM build cost). Instead, optional
solver-backed checking is restricted to lightweight Python **`z3-solver`**
(zero LLVM dependency, opt-in dev/test-only under `tests/verification/property/`):

1. **Direct `dxmt9::ir` bit/mask translation validation (paired with Ephyra):**
   coverage-guided valid-IR generators explore `dxmt9_shader_ssa_opt.cpp`
   integer/bitvector/swizzle/write-mask/DCE passes and shrink counterexamples;
   when a pass rewrites IR, `z3-solver` checks `src -> tgt` equivalence
   directly on `dxmt9::ir` without exporting to upstream LLVM IR or building
   Alive2.
2. **Bitfield cache-key collision (`UNSAT`) checks:** verify non-collision of
   packed bitfield keys (`StageAirCacheKey`, `packDirectSamplerKey`,
   `PipelineKey`) under declared field bounds.
3. **Graduation:** minimize every genuine misoptimization or key collision and
   promote it into a permanent, toolchain-free `tests/native/` regression
   carrying campaign/seed provenance (`R-VERIF-8.5`–`8.8`).

FP/IEEE-754/fast-math semantics and Apple AIR intrinsics stay outside Z3
scope: universal pass soundness belongs to Lean 4 `OptSemantics` (`R-VERIF-28`),
compiled machine-code shape to offline AGX audits (`R-VERIF-9`), and
FP/FTZ/pixel fidelity to MSL↔AIR and Metal GPU oracles (`R-VERIF-21`).

## Cost-guided search

[R-VERIF-8.10–8.13](requirements.md#8-optional-property-testing-fuzzing-and-cost-search)
define an optional search protocol. The [DirectWire search](../../tests/verification/fuzz/README.md#search-directwire-costs)
retains one parent for RAW splits per draw and one for extra commits per
draw on identical bytes. It validates semantics before selection and after
each reduction. The standalone encoder driver's combined maximum remains
a diagnostic on its fixed stream.

The [PE paired check](../../tests/native/pe/pe_query_cost_prop_spec.cpp)
enumerates 1,152 histories with 1–8 qualified ENDs, 0–8 intervening records,
optional BEGIN, accepted or declined ring requests and a terminal FLUSH, close, reset
or stop. It compares grouped and disabled hints against a closed-form
distance sum. A successful cut publishes its prefix before the ring request.
A declined request can therefore leave published work. Neither grouped
outcome sets the individual coverage bit. A pending issue can request FLUSH
once and reuse that coverage on a second poll. Cancellation and outstanding
work are counted separately.

1. Choose a production decision, an independent correctness oracle and a
   counter at that boundary. Declare the input size range, scenario minima,
   per-objective retention limit, stopping budget and reduction predicate.
   Separate typical workload shapes from adversarial cases.
2. Start from a small valid trace. Mutate action order, spans, aliases,
   chunk cuts or completion placement within the legal grammar. Replay both
   policies from equivalent state on identical inputs. Check effects before
   scoring. Isolate any semantic failure or hard budget violation immediately.
3. For cost `C` and input work `W > 0`, rank by `C/W` or paired excess
   `(C_candidate - C_reference)/W` within the class. Keep raw counts and
   separate maxima per metric. Handle zero-work cases with explicit absolute
   bounds. Mutate the retained cases alongside fresh cases and record selection
   order so the search can be replayed.
4. Remove chunks, actions and redundant values while preserving identity,
   dependencies, scenario and the declared excess. Recheck the oracle and
   score from fresh state. Record both traces locally and graduate only the
   reproducible reduced input under [the seed rules](../../tests/verification/fuzz/README.md#graduate-discoveries).

| Search example | Distinguishing inputs | Candidate observations |
|---|---|---|
| Query submission | Isolated qualifying OCCLUSION END versus bursts, intervening BEGIN, draw, writer close, FLUSH, reset | Attempts per qualifying END and intervening records to first covering publication. Count unresolved and cancelled obligations separately |
| Render passes and stores | Clean reads versus real alias hazards, partial clears and later aspect reads | Extra opens and stores per draw versus a legal reference, with RAW safety and attachment values preserved |
| Constants, bindings and chunk cuts | Sparse changes, repeated draws, A → B → A, 511/512/513 records and pending groups | Bytes uploaded per changed live byte, redundant binds and cuts per draw |
| Rings and shader lowering | Wrap under outstanding reads, repeated DISCARD, equivalent shader expressions | Fallbacks per upload or emitted instructions per source operation, with lifetime or shader semantics checked independently |

These are search examples. The [gap inventory](gap.md) identifies missing
automation and observations. An attempted hint is distinct from publication,
and record distance has no time unit. Use [clean paired measurements](../benchmarks/spec.md#comparison-eligibility)
to test a latency hypothesis.

For cross-family policy screening before live wild A/B runs, the
[policy screening](policy-screening/spec.md) contract splits work into Track A
(`R-VERIF-8.15`, deterministic discrete structural cost accounting directly
against production C++ call sites under `tests/verification/hunt/`) and Track B
(`R-VERIF-8.16`, non-gating interval-based time-axis break-even sensitivity
analysis under `experiments/analysis/policy-screening/`).

### Workload shape from recorded counters

[Offline capture comparison](../../tests/verification/fuzz/README.md#compare-a-captures-workload-shape)
uses a saved suite descriptor or a single experiment result. Record the
original result, available file digests, run identity and qualification
status. Check the reviewed application identity and available suite binary
hashes. CoP's executable and its reviewed R2 renderer have distinct identities.
Keep the last PE snapshots separate from host totals. A log can end between
publication intervals.

The mapped ratios are SFIV shared-UP calls per draw and 3DMark05 indexed
calls per draw. Inline UP share, stream-offset frequency, 3DMark06 attachment
histories and CoP retry, lock and pass histories stay unknown. The optional
SFIV guidance chooses a 4–8 draw pattern with the nearest shared-UP fraction
that still exercises all three reviewed actions. A qualified timeout remains
partial. Reject failed captures for guidance. Preserve the original profile,
derived pattern, capture identity and comparison in the report. Replay checks
the embedded evidence and regenerates the schedules. The baseline, property
oracle and cost function are independent of the capture. Neither the pattern
order nor its execution cost is a measured game trace.

## Exact active TLC inventory

The [TLC manifest](../../formal/tla/MANIFEST.toml) declares **110 safety models + 15 progress
configurations + 341 expected counterexamples = 466 configurations**. Every
on-disk `.cfg` must be declared exactly once; missing pairs, duplicates, extras
and count drift fail before TLC. Generated helper modules are imports, not
standalone safety models.

| Owner | Safety models (`tla/<name>.tla` and `.cfg`) |
|---|---|
| DirectWireEncode & pass DAG | [`CommandStreamRefinement`](../../formal/tla/direct_wire/CommandStreamRefinement.tla), [`PassElisionRulesRefinement`](../../formal/tla/direct_wire/PassElisionRulesRefinement.tla), [`DirectWireEncodeLifecycle`](../../formal/tla/direct_wire/DirectWireEncodeLifecycle.tla), [`DirectWireStateRefinement`](../../formal/tla/direct_wire/DirectWireStateRefinement.tla), [`DirectBindingShadowRefinement`](../../formal/tla/direct_wire/DirectBindingShadowRefinement.tla), [`ChunkPassDagRefinement`](../../formal/tla/direct_wire/ChunkPassDagRefinement.tla), [`CrossChunkRenderGraph`](../../formal/tla/direct_wire/CrossChunkRenderGraph.tla), [`QueuedPassContinuation`](../../formal/tla/direct_wire/QueuedPassContinuation.tla), [`PhysicalPassHints`](../../formal/tla/direct_wire/PhysicalPassHints.tla), [`PassStoreElisionRefinement`](../../formal/tla/direct_wire/PassStoreElisionRefinement.tla), [`RenderPassLoadAndMemoryless`](../../formal/tla/direct_wire/RenderPassLoadAndMemoryless.tla), [`TbdrBarrierLiveness`](../../formal/tla/direct_wire/TbdrBarrierLiveness.tla), [`TbdrPassReorderAndSubpassFusion`](../../formal/tla/direct_wire/TbdrPassReorderAndSubpassFusion.tla), [`LiveSubpassTileRewriteAndHoistExecution`](../../formal/tla/direct_wire/LiveSubpassTileRewriteAndHoistExecution.tla), [`MultiSubpassTbdrFusion`](../../formal/tla/direct_wire/MultiSubpassTbdrFusion.tla), [`Metal4PassFenceAndVisibility`](../../formal/tla/direct_wire/Metal4PassFenceAndVisibility.tla), [`MultiReaderFenceAndPresentSync`](../../formal/tla/direct_wire/MultiReaderFenceAndPresentSync.tla), [`DualMaskConstUploadAndHazardRetirement`](../../formal/tla/direct_wire/DualMaskConstUploadAndHazardRetirement.tla), [`DepthAspectOmissionAndFixedPointIr`](../../formal/tla/direct_wire/DepthAspectOmissionAndFixedPointIr.tla) |
| Queue, SPSC & shared rings | [`CommandQueue`](../../formal/tla/rings/CommandQueue.tla), [`ConcurrentProgressSignals`](../../formal/tla/rings/ConcurrentProgressSignals.tla), [`QueueLifecycleRefinement`](../../formal/tla/rings/QueueLifecycleRefinement.tla), [`StateBlockOrderedReplay`](../../formal/tla/rings/StateBlockOrderedReplay.tla), [`SharedCommandRing`](../../formal/tla/rings/SharedCommandRing.tla), [`SharedCommandRingDoorbell`](../../formal/tla/rings/SharedCommandRingDoorbell.tla), [`SharedUploadRing`](../../formal/tla/rings/SharedUploadRing.tla), [`SharedUploadRingConsumerTracker`](../../formal/tla/rings/SharedUploadRingConsumerTracker.tla), [`UmaConstRingDirectBind`](../../formal/tla/rings/UmaConstRingDirectBind.tla), [`PackedSuballocTrimAndUploadCursor`](../../formal/tla/rings/PackedSuballocTrimAndUploadCursor.tla), [`DirectRingPayloadAndUploadCommit`](../../formal/tla/rings/DirectRingPayloadAndUploadCommit.tla), [`ChunkSharedHandlesAndRingCacheLine`](../../formal/tla/rings/ChunkSharedHandlesAndRingCacheLine.tla), [`ZeroCopyUmaRingAndRename`](../../formal/tla/rings/ZeroCopyUmaRingAndRename.tla), [`UmaTextureUploadAndDynamicStream`](../../formal/tla/rings/UmaTextureUploadAndDynamicStream.tla), [`UmaSliceOverrideAndRingFlush`](../../formal/tla/rings/UmaSliceOverrideAndRingFlush.tla), [`DirectDynamicSlabRingAndConstBuckets`](../../formal/tla/rings/DirectDynamicSlabRingAndConstBuckets.tla), [`DenseResourceIdAndSpscQueue`](../../formal/tla/rings/DenseResourceIdAndSpscQueue.tla), [`SpscQueuePagedArenaAndCommitOptsPool`](../../formal/tla/rings/SpscQueuePagedArenaAndCommitOptsPool.tla), [`ConstRingCrossCbRetentionAndPresentPacing`](../../formal/tla/rings/ConstRingCrossCbRetentionAndPresentPacing.tla), [`ConstBankSliceCacheRetention`](../../formal/tla/rings/ConstBankSliceCacheRetention.tla), [`SharedRingPresentPacingAndLazyArena`](../../formal/tla/rings/SharedRingPresentPacingAndLazyArena.tla) |
| Resources & synchronization | [`ResourceLifetime`](../../formal/tla/resources/ResourceLifetime.tla), [`Low4GBTextureBacking`](../../formal/tla/resources/Low4GBTextureBacking.tla), [`ReplayWaterlineAndNoSharedPtr`](../../formal/tla/resources/ReplayWaterlineAndNoSharedPtr.tla), [`WireObjectRegistry`](../../formal/tla/resources/WireObjectRegistry.tla), [`DirectWireWarmPinCache`](../../formal/tla/resources/DirectWireWarmPinCache.tla), [`LockFreeHandleCache`](../../formal/tla/resources/LockFreeHandleCache.tla), [`BufferBackingVersioning`](../../formal/tla/resources/BufferBackingVersioning.tla), [`ZeroCopyManagedUmaAndLockSplit`](../../formal/tla/resources/ZeroCopyManagedUmaAndLockSplit.tla), [`DynamicBufferStagedRingRefinement`](../../formal/tla/resources/DynamicBufferStagedRingRefinement.tla), [`NoOverwriteByteRange`](../../formal/tla/resources/NoOverwriteByteRange.tla), [`LockScopeRefinement`](../../formal/tla/resources/LockScopeRefinement.tla), [`ProducerMarkReclaim`](../../formal/tla/resources/ProducerMarkReclaim.tla), [`SurfaceUploadRing`](../../formal/tla/resources/SurfaceUploadRing.tla), [`InlineTextureStaging`](../../formal/tla/resources/InlineTextureStaging.tla), [`HeapUntrackedAndMirrorDedup`](../../formal/tla/resources/HeapUntrackedAndMirrorDedup.tla), [`AutogenMipGeneration`](../../formal/tla/resources/AutogenMipGeneration.tla), [`TrackCMemoryAndPassClosure`](../../formal/tla/resources/TrackCMemoryAndPassClosure.tla) |
| Metal 4, PSO & encoders | [`DrawPsoIdentity`](../../formal/tla/pipeline/DrawPsoIdentity.tla), [`DirectPsoMemo`](../../formal/tla/pipeline/DirectPsoMemo.tla), [`PsoSlotPublication`](../../formal/tla/pipeline/PsoSlotPublication.tla), [`AsyncPsoPrefetch`](../../formal/tla/pipeline/AsyncPsoPrefetch.tla), [`FunctionConstantSpecialization`](../../formal/tla/pipeline/FunctionConstantSpecialization.tla), [`VsConstantBankSplit`](../../formal/tla/pipeline/VsConstantBankSplit.tla), [`EncoderLifecycle`](../../formal/tla/pipeline/EncoderLifecycle.tla), [`Metal4CommandAllocatorAndSync`](../../formal/tla/pipeline/Metal4CommandAllocatorAndSync.tla), [`EncodeInitResidencyAndCompletionPool`](../../formal/tla/pipeline/EncodeInitResidencyAndCompletionPool.tla), [`Metal4ArchiveAndCrossFrameElision`](../../formal/tla/pipeline/Metal4ArchiveAndCrossFrameElision.tla), [`LayeredArchiveMultiGenAndSubBankConsts`](../../formal/tla/pipeline/LayeredArchiveMultiGenAndSubBankConsts.tla), [`ArchiveSaveJoin`](../../formal/tla/pipeline/ArchiveSaveJoin.tla), [`ArchiveCompactionSafety`](../../formal/tla/pipeline/ArchiveCompactionSafety.tla), [`ShaderDualBackendCache`](../../formal/tla/pipeline/ShaderDualBackendCache.tla), [`DirectAirDefaultPromotionAndTileInput`](../../formal/tla/pipeline/DirectAirDefaultPromotionAndTileInput.tla), [`UnifiedShaderIrPipeline`](../../formal/tla/pipeline/UnifiedShaderIrPipeline.tla), [`AirDynamicBankSwitch`](../../formal/tla/pipeline/AirDynamicBankSwitch.tla) |
| PE recorder & StateBlock | [`PeRecorderCommit`](../../formal/tla/pe/PeRecorderCommit.tla), [`PeRecorderSettlement`](../../formal/tla/pe/PeRecorderSettlement.tla), [`PeRecorderTransition`](../../formal/tla/pe/PeRecorderTransition.tla), [`PeDeferredUnixRelease`](../../formal/tla/pe/PeDeferredUnixRelease.tla), [`PeConstCutAndEventStallKick`](../../formal/tla/pe/PeConstCutAndEventStallKick.tla), [`IndexedConstTransport`](../../formal/tla/pe/IndexedConstTransport.tla), [`PeHotPathDietAndInlineBind`](../../formal/tla/pe/PeHotPathDietAndInlineBind.tla), [`PeStateBlockTransaction`](../../formal/tla/pe/PeStateBlockTransaction.tla), [`PeStateBlockValues`](../../formal/tla/pe/PeStateBlockValues.tla) |
| Presentation & WSI | [`PresentFrameLatency`](../../formal/tla/present/PresentFrameLatency.tla), [`PresentIdAba`](../../formal/tla/present/PresentIdAba.tla), [`PresentCbSplit`](../../formal/tla/present/PresentCbSplit.tla), [`WsiPresenterReplacement`](../../formal/tla/present/WsiPresenterReplacement.tla), [`DeviceResetDrain`](../../formal/tla/present/DeviceResetDrain.tla) |
| Queries | [`PeQuerySubmissionHints`](../../formal/tla/queries/PeQuerySubmissionHints.tla), [`PeOcclusionHistory`](../../formal/tla/queries/PeOcclusionHistory.tla), [`QuerySeqId`](../../formal/tla/queries/QuerySeqId.tla), [`QueryPublicationFence`](../../formal/tla/queries/QueryPublicationFence.tla), [`QueryCoveredPending`](../../formal/tla/queries/QueryCoveredPending.tla), [`QueryReplayReceipt`](../../formal/tla/queries/QueryReplayReceipt.tla), [`QueryInitializerFence`](../../formal/tla/queries/QueryInitializerFence.tla), [`QueryOcclusionResults`](../../formal/tla/queries/QueryOcclusionResults.tla), [`Metal4VisibilityAccumulation`](../../formal/tla/queries/Metal4VisibilityAccumulation.tla), [`SharedQueryTable`](../../formal/tla/queries/SharedQueryTable.tla) |
| Tracing | [`TracingBatchTransport`](../../formal/tla/tracing/TracingBatchTransport.tla), [`TracingGpuRetirement`](../../formal/tla/tracing/TracingGpuRetirement.tla), [`TracingSessionLifecycle`](../../formal/tla/tracing/TracingSessionLifecycle.tla) |

`ArchiveSaveJoin` covers the second milestone joining the first save while
holding the archive mutex. After successful base serialization the worker
must publish without that mutex. The replacement observes the base after
join. The negative control restores the circular wait and violates
`NoJoinCycle`. This safety check assumes the external serializer returns.

### Progress configurations

- [DirectWireEncodeLifecycle.progress.cfg](../../formal/tla/direct_wire/DirectWireEncodeLifecycle.progress.cfg)
- [PeQuerySubmissionHints.progress.cfg](../../formal/tla/queries/PeQuerySubmissionHints.progress.cfg)
- [QueryReplayReceipt.progress.cfg](../../formal/tla/queries/QueryReplayReceipt.progress.cfg)
- [TracingGpuRetirement.progress.cfg](../../formal/tla/tracing/TracingGpuRetirement.progress.cfg)
- [TracingSessionLifecycle.progress.cfg](../../formal/tla/tracing/TracingSessionLifecycle.progress.cfg)

### PE query submission evidence

`PeQuerySubmissionHints` models one tracked object and a second qualified
occlusion object on a device. It reduces the EVENT threshold from 16 of 32
to 2 of 3 and the adaptive quiet interval from 64 to two issues. It keeps
the two-END occlusion history and one-attempt budget, and compares stall ages
with an ordered reference. A deferred group belongs to one writer. The most
recent occlusion boundary decides whether a draw may spend the attempt.
The model tracks the reference boundary separately from the recorder pause
bit. END admission and hint registration form one action. A delayed
registration that overwrites a later BEGIN violates `CutAfterEnd`. The same
invariant catches a draw that bypasses an eligible group.
A deferred submission never sets the query's local coverage bit. Repeating
a request for an already submitted prefix cannot move it back to pending.
Reset invalidates history. A superseding issue or reset cancels the old
FLUSH obligation. Weakly fair submission, completion and observation give progress
for a surviving request. The shared ring, query table and GPU contribution
protocols have separate models. This bound excludes driver timings, concrete
resource contents and C++ memory ordering.

`PeQueryStallTracker::onEnd`, `notePending`, `PeOcclusionHintBudget` and
`needsQueryFlush` implement the corresponding decisions. The conditional
child guard serializes whole issue and poll operations on multithreaded
devices. Alternative policies in the model serve as comparison cases.
The native `dxmt9-pe-query-stall-prop-spec` exercises adaptive EVENT and
grouped OCCLUSION. It compares the
production 64-bit history with a deque, checks the lower 32-bit threshold
and enumerates competing devices, writer closure, UP fallback and intervening
BEGIN/END sequences. The [public query fixtures](../d3d9/queries/spec.md)
check progress and visible results, including software-transformed draws,
cross-thread BEGIN and two readers polling one EVENT.
Negative controls cover repeated polls, non-FLUSH training, loss of the
latch or adaptive qualification, missing quiet expiry, stale epoch or
occlusion history, per-object budget, missing or premature group cuts, delayed
registration, retained groups, early result success and false coverage.
A separate temporal control checks that a rejected hint mistaken for coverage
can strand FLUSH indefinitely.

### Occlusion history experiment

[`PeOcclusionHistory`](../../formal/tla/queries/PeOcclusionHistory.tla) checks an experimental
choice between immediate and grouped submission. Count every qualified END,
even after the optional attempt is spent. Only a published Present closes an
interval. The choice reads the last eight closed intervals. At least six must
have one qualified END and none may have more than one. The model uses one
object, a generation change, one device reset, two initial window shapes
and at most three subsequent Presents per epoch. Controls exercise the
threshold, open interval, counting after the attempt, overlapping candidates,
generation and epoch. The [test-only selector](../../tests/native/pe/pe_occlusion_history_helper.hpp)
and `dxmt9-pe-query-cost-prop-spec` cover all 6,561 ternary windows and
separate publication distance from per-issue FLUSH coverage. The
`dxmt9-pe-query-stall-prop-spec` exercises the production stall tracker.
No live query policy depends on the selector. It predicts neither GPU
readiness nor time saved.

### Queued attachment continuations

[`QueuedPassContinuation`](../../formal/tla/direct_wire/QueuedPassContinuation.tla) models one
aspect, two or three chunks, a compatible continuation, a full clear and a
possible flush. `NoDiscardedRead` compares at the reload before the clear.
`CountOnce` reconciles eager and pending discard counts at drain.
`FreshClearElided` and `NoStalePeek` require current visibility and no
intervening reload when resolving a carried store at a planned middle
close. Seven controls cover premature discard, double counting, loss of
a visible clear and reliance on the previous peek.

[`PhysicalPassHints`](../../formal/tla/direct_wire/PhysicalPassHints.tla) distinguishes a query
handled in the pass from visibility fallback and a record limit split.
`HintScope` ties carried hints to the physical pass. `NoLostReload` checks
a compatible draw after a query. `NoLostSample` checks a second surface
reusing the first color slot before the first surface is cleared.
`DeadStoreElided` checks that both query close paths consume a dead
pending store when a later full clear is its first use.
`ReattachOmittedStencil` requires a new encoder if an omitted stencil
aspect becomes live. On a depth-only format a spurious reopen can
instead violate `NoLostReload`. Six controls force eager discard, stale
mask reuse, a split shifted by handled queries, a missed discard and
both stencil errors. `ChunkPassDag::build` and the live encoder share
`DirectEncodeState::needsDsReopen`. `DirectMetalEncoder::encodeWireChunk`
scopes unresolved masks and fresh liveness to the open pass.
See [pass lowering](../backend/pass-lowering/spec.md#42-queued-continuation-and-attachment-lifetime).

[`PassStoreElisionRefinement`](../../formal/tla/direct_wire/PassStoreElisionRefinement.tla) models
`SplitDraw` as a physical close and reload of the same depth buffer. The
`IgnorePhysicalSplit` control incorrectly looks through it to a later clear.
`predictEagerDsDiscardWithStatus` stops at a change of sRGB write mode
or a possible read of a color or depth attachment. The native and
[Ephyra tests](../../tests/verification/fuzz/README.md#physical-pass-fallback) check
both while decoding actual wire records.

[`Metal4VisibilityAccumulation`](../../formal/tla/queries/Metal4VisibilityAccumulation.tla)
checks one to three counting intervals and up to two overlapping owners.
The model permits Reset to invalidate earlier slots. `NoInventedOrLostSamples`
compares the sum credited to each immutable owner at completion with the
serial draw counts. Three controls reset every pass, reset after an
owner ends or ignore an inherited scope during fusion.
`needsPassVisibility` and `mustAccumulateVisibility` select attachment
and accumulation in both pass builders. The [query implementation](../d3d9/queries/spec.md#4-d3dquerytype_occlusion)
defines when to zero, arm, retire and recycle the slots.

The [queued replay](../../tests/verification/fuzz/README.md#queued-pass-replay) uses
`dxmt9-cross-chunk-render-graph-prop-spec` to compare attachment loads,
final memory, pass count and effective actions across seven schedules.
`dxmt9-direct-wire-metal-oracle-spec` checks every output pixel, visibility
samples, query splits and Metal depth store actions on the real queue.
A symbolic load can fail even when
final memory agrees. The bounded model excludes concrete bytes, inter-thread
memory order, GPU timing and arbitrary aliasing.

### Ordered command stream evidence

`CommandStreamRefinement` checks seven independent projections against serial
observations. Prefix partitions at most five records, reduces the threshold
from 512 to one and permits one idle cut outside a pending group. Repeat
compares a two-valued binding and the current base vertex. Constants checks
two registers with arbitrary live sets, accepted draws and rejected attempts.
Slab and UP track two slots and at most three pending reads, including
fallback and abandoned reservations. UpBindings models the stream-0 tuple
and index binding separately from the selection captured by a StateBlock.
Mapping models a private two-alias candidate, partial failure, a stale revision
and an outstanding capture whose GPU stamp can arrive after installation.
`MappingSound` requires full preparation before installation, a balanced
reservation on abort and a reachable original while either owner needs it.

The production decisions are in `shouldPublishCommandPrefix`,
`canRepeatIndexed`, `MetalDirectBackendOps::tryRepeatIndexed`,
`PeShaderConstMeta::readsDirtyBank`, `chooseRetiredSlab`, `UmaUpLayout::live`,
`D3D9DeviceImpl::resetUpBindingsLocked`, `PendingDirectRing` and
`Pool::enableDirectDynamicBufferRing`. The native
`dxmt9-command-stream-prop-spec` and `dxmt9-direct-wire-encode-spec` exercise
the predicates, byte arithmetic, capacity boundaries and failure paths.
The `dxmt9-command-stream-metal-oracle-spec` and the
[public PE fixture](../../tests/conformance/d3d9/evidence/command-stream-20261216.md)
compare exact pixels and exercise actual binding and completion paths.

The twelve controls permit repeated prefix cuts, a cut inside a group, stale
bindings, stale base vertices, forgotten dirty registers, reuse of an occupied
slab, early UP retirement, a retained UP binding, an implicit reset captured
in a StateBlock, early mapping installation, installation after a revision
change or loss of a late GPU stamp. These projections exclude scheduling time,
Metal execution, concrete pointer arithmetic, weak memory ordering and
arbitrary compositions of the seven lanes. The shared-ring and query models retain their own bounds.

### Indexed constants and programmable pipelines

[`IndexedConstTransport`](../../formal/tla/pe/IndexedConstTransport.tla) models one stage
with three two-valued registers. A two-register threshold exercises narrow
and wide dirty intervals. `SetReg` updates the serial file, `StaticLow`
represents a filtered subbank update and `Refuse` leaves pending edits intact.
`Indexed` publishes a complete alias, applies a sparse update or gathers
an indexed file. With a live alias, a narrow update preserves an interval
in the stage shadow. Its hull includes any unchanged gap copied from the
alias. Exact restoration can clear the interval. `Materialize` preserves
the logical file before release. `PatchValid` checks that an interval is
contiguous and belongs to a live alias. `SettledRegistersAgree` protects
every clean register. `IndexedReadsAgree` compares a draw with the serial
file. Six controls lose a live alias, settle on refusal, drop a pending high
register, skip a gap, retain a patch across replacement or bind stale bytes.
`UmaConstRingDirectBind` separately models the completion and promotion
protocol.

The [PE transport](../d3d9/recorder/spec.md#64-command-stream-paths) binds
these transitions to `PeShaderConstMeta::transport`, admission and retry.
The [encoder](../backend/direct-wire-encode/spec.md#45-indexed-constant-visibility)
binds the file to `DirectEncodeState` and the Metal upload path.
`dxmt9-wave4-pe-ring-warm-pin-prop-spec` covers the PE bounds, filtered
writes and capacity refusal. `dxmt9-uma-flat-overlay-prop-spec` compares
actual records and alias-free snapshots with independent VS and PS byte
arrays.
`dxmt9-pe-const-cut-and-uma-ring-prop-spec` checks relative addressing and
copy counters on Metal.

[`DirectPsoMemo`](../../formal/tla/pipeline/DirectPsoMemo.tla) puts four abstract inputs in one
two-way set. Inputs include colliding tags, different draw details and
different generations. `Draw` compares against serial selection, `Fail`
cannot publish an unusable handle and `OpenPass` clears the encoder binding.
`OnlyReadyEntries` and `DrawUsesSerialPso` catch the three controls for
publishing failure, using tag equality alone and omitting a required rebind.
The [production memo](../backend/direct-wire-encode/spec.md#46-programmable-draw-pipeline-reuse)
uses the same replacement and binding rules. `dxmt9-direct-pso-memo-prop-spec`
checks canonical key dependencies, collisions, metadata invalidation and
restarts. `dxmt9-direct-wire-metal-oracle-spec` compares enabled and disabled
queues on A → B → A across readback. The
[public PE fixture](../../tests/conformance/d3d9/evidence/command-stream-20261216.md)
checks both mechanisms through Wine.

These models abstract the allocator, concrete byte layout, shader lowering,
cache distribution, thread scheduling and Metal execution. GPU observations
and time measurements retain their separate qualification rules.

### Expected counterexamples

Every counterexample configuration declared in `formal/tla/MANIFEST.toml`
must fail at its named runner predicate. A nonzero process status
alone is insufficient. `ResourceLifetime` additionally requires the
historical staged-upload/destroy/free trace. A negative control turning green
is a verification failure. `formal/prove.py` checks the manifest against
disk on every run.

The [COM lifetime model](../../formal/tla/pe/ComContainerLifetime.tla)
separates parent acquisition from first public reference publication.
The [queue model](../../formal/tla/rings/DenseResourceIdAndSpscQueue.tla)
uses two physical slots and three consecutive sequence IDs to check that a
delayed retire operation cannot claim a reused slot. The production
`DirectEncodeQueue::PendingRingSlot` tags each phase with the generation of
the 128-slot ring. Native stress tests under TSan check the C++ accesses.

## Execution and evidence limits

Run `bash scripts/check/verify_tla.sh` (or `meson test -C build --suite tla`, `dxmt9-verify-tla-<domain>` per domain, or `dxmt9-verify-tla-inventory` for manifest/table checks only). Set
`TLA2TOOLS_JAR` to an available TLC jar and optionally `DXMT9_TLC_WORKERS`;
the runner otherwise uses installed `tlc` or downloads the tools jar.
The runner checks generated PE vocabulary freshness before model checking.
Each model's constants and corresponding `.cfg` define its finite domain;
reviewers must compare those bounds with live capacities rather than treating
bounded success as an unbounded proof.

Safety/progress configurations must pass; negative configurations must produce
the exact expected invariant or temporal violation. Lifecycle failure must
preserve prefix-drain-before-release, no retry after effects, exact backing
capture and completion waterlines. State refinement compares serial D3D9
semantics with dirty-mask re-emission, pending-clear flush and alias hazards.

Generated PE tables bind production vocabulary, not automatically every C++
transition. Shared native predicates and fake-backend tests supply code-level
binding. No TLC result proves arbitrary C++ memory ordering, PE byte layout,
allocator behavior, Metal driver/API semantics, concrete shader bytes, pixels
or performance. Deterministic GPU/Wine evidence and T17/T18 remain separately
required by [requirements.md](requirements.md) and the
[DirectWireEncode evidence tracker](../backend/direct-wire-encode/gap.md).

## Offline AGX shader verification

Traceability: `R-VERIF-9.1`–`9.6`, `R-CORE-SHADER-8.12`.

- **Pinned disassembler isolation:** `subprojects/applegpu/` vendors the
  unmodified BSD-3-Clause `dougallj/applegpu` disassembler and archive extractor
  (`28dd80468d4a6c94fa4dac34ed488196f5fedc5f`), verified by
  `scripts/check/check_applegpu_pin.py` (`dxmt9-applegpu-pin`). It is built
  only on native darwin dev/test runs and never linked into PE or unix runtime
  binaries.
- **Manifest and parity audit:** `tests/native/shader/agx/MANIFEST.toml`
  inventories upstream provenance, policy exclusions, committed control
  fixtures under `tests/native/shader/agx/fixtures/`, and live `dxmt9` cases.
  `scripts/check/check_shader_agx_manifest.py` (`dxmt9-shader-agx-manifest-check`
  plus negative tests in `dxmt9-test-check-shader-agx-manifest`) enforces
  SHA-256 disk parity and emitter case-ID parity without Metal/GPU dependencies.
- **Live audit and provenance receipt:** `scripts/check/audit_shader_agx.py`
  (`dxmt9-shader-agx-audit`) chains `dxmt9-agx-case-emitter` (production
  `makeDrawShaderSource` + `resolveVSOutLayoutForShaderPair`),
  `dxmt9-agx-archive-compile` (`MTLBinaryArchive` compilation),
  `dxmt9-applegpu-archive-extractor`, and `disassemble.py`, emitting a
  `dxmt9.agx_audit_receipt.v1` JSON receipt (`agx_audit_receipt.json` under
  the test build dir).
- **Explicit exclusions:** Offline G13 disassembly verifies Metal-compiled
  instruction and register shape (`stack_store`/`stack_load`, `uniform_store`,
  `sample_mask`, `zs_emit`, `sin_pt_1`/`sin_pt_2`, `.sat`, `fmadd16`). It does
  not prove D3D9 pixel parity, runtime memory bandwidth, or non-G13 hardware
  variants, and does not replace `shader_runner_dxmt9` or Xcode encoder
  counters.

## Unbounded Lean 4 proofs, reflection codegen & differential binding

Traceability: `R-VERIF-17`, `R-VERIF-21`, `R-VERIF-22` (meta contracts) and
domain-owned formal contracts listed in the ownership table above.

- **Rings (`Dxmt9Rings`, `dxmt9-verify-lean-rings`):** Unbounded parametric
  proofs + executable oracle (`dxmt9-ring-lean-differential-spec`) + Ephyra
  `ring-proof` across all 5 ring families — owned by
  [specs/backend/memory-lifetime/](../backend/memory-lifetime/spec.md).
- **Stateful & shader-policy subsystems (`Dxmt9Formal`, `dxmt9-verify-lean-formal`,
  84 core-only theorems):** Unbounded proofs + differential oracle
  (`dxmt9-state-lean-differential-spec`, `dxmt9-formal-lean-differential-spec`)
  for state/binding shadow & PSO memo
  ([direct-wire-encode](../backend/direct-wire-encode/spec.md)), pass elision &
  TBDR barriers ([pass-lowering](../backend/pass-lowering/spec.md)), resource
  lifetime & ABA ([memory-lifetime](../backend/memory-lifetime/spec.md)), query
  lifecycle ([queries](../d3d9/queries/spec.md)), V2 chunk validation
  ([recorder](../d3d9/recorder/spec.md)), and shader policy tables
  ([shader](../d3d9/shader/spec.md)).
- **API semantic translation & `constexpr` reflection (`Dxmt9Semantics`,
  `dxmt9-verify-lean-semantics`, 227 core-only theorems across 26 modules):**
  Independent `Sem_D3D9` → `Translate` → `Sem_Metal` commutative proofs,
  executable differential oracle (`dxmt9-semantics-lean-differential-spec`,
  4,153 queries), Apple Silicon Metal GPU grounding
  (`dxmt9-semantics-metal-gpu-oracle-spec`), and `dxmt9-semantics-codegen`
  emitting 10 checked-in zero-drift C++23 `constexpr` reflection headers
  (`scripts/codegen/gen_lean_semantics_tables.sh --check`) across
  [specs/d3d9/](../d3d9/spec.md), [formats](../d3d9/formats/spec.md),
  [caps](../d3d9/caps/spec.md), [shader](../d3d9/shader/spec.md),
  [wsi](../d3d9/wsi/spec.md), [specs/backend/](../backend/spec.md),
  [direct-wire-encode](../backend/direct-wire-encode/spec.md), and
  [surface-ops](../backend/surface-ops/spec.md).
- **Runtime/proof module boundary (`R-VERIF-17.3`):** Separate executable
  `*Defs`/`*Core` modules consumed by `ValidatorMain`/`OracleMain`/`CodegenMain`
  from proof-only `*Proofs`/`*Lemmas`/`*Sound`/`NegativeControls`/`AxiomAudit`/
  `StatementsAudit` modules compiled only under library/proof targets; isolate
  `import Lean` metaprogramming to `Dxmt9Semantics/Codegen/CppExtract.lean`
  (codegen-only); enforce via automated Lake import-graph / `.rsp` link-input
  auditing so proof-only changes do not bloat or relink runtime binaries.
- **Headline theorem signature pin (`R-VERIF-17.4`):** Pair each package's
  `AxiomAudit.lean` and `NegativeControls.lean` with a proof-only
  `StatementsAudit.lean` that pins exact types of headline soundness/refinement
  theorems and runs unconditionally inside `formal/prove.py --lean` and
  `dxmt9-verify-lean-*` gates.
- **Five-pillar C++23 + Lean 4 (+ TLA+) coupling, header-unit compilation & shallow FSM binding shells (`R-VERIF-17.3`–`17.4`, `R-VERIF-22.5`–`22.12`):**
  Combine (1) Lean pure functional kernels (POD `struct`s, closed `enum class`es,
  trivial tagged-POD effects, bounded `for` loops, pure FSM `step` functions)
  hosted in shallow C++23 `FormalFsm<Model, EffectOps>` + `SeqId<Tag>` shells
  under `-Werror=switch`, (2) declarative `dxmt9_cpp_header%` header-unit
  compilation (`CppDecl` AST, `HeaderSymTab`, auto `#include` inference, and
  generated POD/ABI/cardinality `static_assert`s), (3) `CppExtract.lean` TCB
  defense via fixed-width `UInt`/`Int`/`BitVec` kernels + mandatory boundary
  differential oracles, (4) `StatementsAudit.lean` theorem-signature pins, and
  (5) `*Defs`/`*Proof` module separation paired with TLA+/TLC + TLAPS for
  concurrency/waterlines/liveness (see
  [cpp-reflection/spec.md](cpp-reflection/spec.md)).
