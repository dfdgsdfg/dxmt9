---
type: "Spec Requirements"
title: "Verification Requirements"
description: "Verification requirements and compatibility contracts."
tags: [specs, verification, requirements]
---

# Verification Requirements

The verification layer provides machine-checked evidence that the most
error-prone concurrent and stateful subsystems of dxmt9 satisfy their
behavioral specifications. Informal English specs and code review are
necessary but not sufficient for these subsystems.

---

DirectWireEncode is the sole documented execution architecture; T17/T18 Wine
qualification remains tracked in [gap.md](gap.md). The authoritative active
model, theorem-suite, and generated-artifact inventory lives in
`formal/MANIFEST.toml` and `formal/tla/MANIFEST.toml` (summarized in
[spec.md](spec.md)).

> **Meta-spec scope (`R-VERIF-41.1`):** `specs/verification/` owns
> verification methodology, evidence ladders, Lean 4 hygiene & reflection
> contracts, workspace/manifest schemas, and binding/orchestration rules only.
> All domain-specific formal verification contracts — both relocated legacy
> `R-VERIF-2`–`5`, `7`, `10`–`16`, `18`–`20`, `23`–`40` and all new
> domain-owned formal obligations using the independent **`F-<DOMAIN>-<N>.<M>`**
> prefix — live in their owning `specs/<domain>/` specs.

## 1. Scope

**R-VERIF-1.1** Formal verification is required for any subsystem where
correctness depends on the interleaving of two or more concurrent agents
(threads, callbacks, GPU signals).

**R-VERIF-1.2** Formal verification is required for any subsystem where
safety depends on a protocol tracked by monotonically advancing counters
(sequence IDs, reference counts, fence values).

**R-VERIF-1.3** Unbounded formal theorem proving and verified `generated/`
reflection are required for API-semantic, coordinate, shader-lowering,
format/swizzle, and lock-flag translations (`R-VERIF-18`–`40`, `R-VERIF-22`).
Formal modeling remains optional only for local non-API pure value helpers
outside those scopes, which are covered by domain unit and property tests.

**R-VERIF-1.4** For each verified subsystem, the formal spec must:
- Identify all agents and their actions.
- Identify all safety invariants that must hold in every reachable state.
- Identify all liveness properties that must hold under fair scheduling.
- Trace each property back to a requirement ID in `d3d9/` or `backend/`.

**R-VERIF-1.5** A rendering-performance lane must treat formal or exhaustive
finite-state refinement as the default first correctness layer when it changes
observable rendering through command reordering, state-shadow or cache reuse,
pass/action elision, encoder partitioning, deferred completion, resource
lifetime, or concurrent execution. The model must describe the serial reference
behavior and prove that every optimized transition either refines it or rejects
the candidate before externally visible side effects. A lane that does not use
this layer must document why its correctness reduces to a pure value transform
or to GPU behavior outside the finite-state abstraction.

**R-VERIF-1.6** Formal evidence for rendering correctness must be attached to
the implementation by deterministic code-level evidence. Transition predicates
used by the model must be implemented as shared pure functions where practical,
and native truth-table, property, or fake-backend tests must compare the C++
decisions with the modeled transition relation. A green model without this
binding is evidence about the abstraction only, not about the production path.

**R-VERIF-1.7** A model must state what it does not prove. In particular,
abstract state or temporal logic does not by itself prove shader byte layout,
Metal API/driver behavior, resource contents, floating-point results, or final
pixels. A lane that can change those observables must add a deterministic GPU
readback, shader-runner, same-input replay, or equivalent oracle before wild
application evidence is used for promotion.

**R-VERIF-1.8** Wild runs are discovery and final integration evidence, not the
first or sole proof of a stateful rendering optimization. A lane may use a wild
run to discover an unmodeled trace, but default-on promotion requires the
applicable formal/exhaustive, model-to-code, and deterministic GPU evidence to
be green first. Any reproducible visual failure blocks promotion even when
Metal validation, command-buffer status, and GPU error counters are clean.

**R-VERIF-1.9 (Six-stage execution loop: spec, formal/temporal, red-first test, implementation, conditional fuzz/hunt, hardware grounding)**
Behavioral changes, stateful optimizations, and defect fixes MUST follow the
six-stage execution order below (skipping stages only when explicitly outside
scope per `R-VERIF-1.1`–`1.5`):
1. **Spec (`specs/<domain>/`)**: define observable contracts, invariants, and
   explicit exclusions before writing runtime code.
2. **Formal / Temporal + Reflection (`formal/` → `src/*/generated/`)**: prove
   applicable unbounded pure kernels/FSMs in Lean 4 (regenerating zero-drift
   `*.generated.hpp` headers via `R-VERIF-22`) and bounded concurrency,
   liveness, and named negative controls in TLA+ (`TLC`/`TLAPS`).
3. **Failing Unit / `MockOps` Test First (Red)**: author a deterministic
   failing native unit, property, or differential test under `tests/native/`
   or `tests/verification/property/` **before** editing production runtime
   logic — reproducing the bug for defects, or asserting the intended contract
   (including `FormalFsm<Model, MockOps>` effect traces and boundary cases)
   for new features and optimizations.
4. **Implementation (Green)**: implement production C++/ObjC++ runtime code
   and `EffectOps` side effects to turn the red tests, generated/differential
   checks, and 4-way lockstep `-Werror` builds green without duplicating proved
   Lean transitions.
5. **Conditional Post-Green Fuzz / Hunt (On-Demand)**: once Stage 4 is green,
   run targeted Ephyra malformed-input fuzzing, valid-grammar C ABI PBT, or
   cost/temporal schedule hunting (`tests/verification/{fuzz,property,hunt}/`)
   whenever the change modifies wire parsing/validation, pass DAG/TBDR
   scheduling, ring/lifetime/waterline protocols, query scheduling, or shader
   SSA IR optimization passes; omit for isolated scalar/config edits already
   exhaustively covered by Stages 2–4.
6. **Hardware / Wild Grounding**: validate concrete bytes, FP/ULP, Metal
   driver behavior, pixels, public COM/`HRESULT` parity, and wild app stability
   via Metal GPU oracles (`*_gpu_spec.mm`), `shader_runner_dxmt9`, Wine
   conformance, and supervised wild runs (`experiments/`).

---

## 2–5 & 7. Domain-Owned Formal Verification Contracts (Relocated per `R-VERIF-41.1`)

All domain-specific formal requirements live in their owning domain
specifications. Legacy relocated contracts keep their `R-VERIF-*` IDs
unchanged; all new domain-owned formal obligations use the independent
**`F-<DOMAIN>-<N>.<M>`** prefix (distinct from functional `R-*` requirements):

| Owning Domain Spec | Relocated Legacy & `F-<DOMAIN>-*` Formal Contracts |
|---|---|
| [specs/d3d9/requirements.md](../d3d9/requirements.md#12-formal-verification-contracts-domain-owned) | `F-CORE-1.1`–`1.4` (Resource Creation), `F-CORE-2.1`–`2.3` (Device/Scene FSM & Reset Drain), `F-CORE-3.1`–`3.3` (COM Dual RefCount/Ownership & VRAM Conservation), `F-CORE-4.1`–`4.2` (SWVP↔GPU Refinement & `HRESULT` Fail-Closed), `R-VERIF-25` (Resource Copy), `R-VERIF-29` (StateBlock/Defaults), `R-VERIF-30` (FVF/Topology), `R-VERIF-40` (Transform/MultiplyTransform) |
| [specs/d3d9/formats/requirements.md](../d3d9/formats/requirements.md#formal-verification-contracts-r-verif-20-r-verif-34) | `R-VERIF-20` (Formats/Swizzle/State/`D3DLOCK_*`), `R-VERIF-34` (Format Layout/Mip/Sub-Rect) |
| [specs/d3d9/caps/requirements.md](../d3d9/caps/requirements.md#formal-verification-contracts-r-verif-35-f-caps-1) | `F-CAPS-1.1`–`1.3` (Factory/Caps Cross-Consistency Algebra), `R-VERIF-35` (Format Caps, `CheckDeviceFormat` & MSAA) |
| [specs/d3d9/shader/requirements.md](../d3d9/shader/requirements.md#14-formal-verification-contracts-domain-owned) | `F-SHADER-1.1`–`1.4` (ALU/`MOVA` Parity), `F-SHADER-2.1`–`2.3` (D3DBC Validator & Tex-Sample/Derivative Parity), `R-VERIF-16` (Shader Policy/Banks), `R-VERIF-19` (Shader/SM3 Varying), `R-VERIF-26` (D3DBC), `R-VERIF-27` (FFP TSS/TexGen), `R-VERIF-28` (SSA Opt), `R-VERIF-31` (AIR Cache/FP16), `R-VERIF-32` (FFP Lighting/Clip/Fog), `R-VERIF-36` (Control Flow/`FCMP_UNE`), `R-VERIF-37` (FFP Skinning/Points) |
| [specs/d3d9/queries/requirements.md](../d3d9/queries/requirements.md#formal-verification-contracts-r-verif-5-r-verif-14-f-query-1) | `F-QUERY-1.1`–`1.3` (Query Public API FSM, `GetDataSize` & `GetData` Semantics), `R-VERIF-5.1`–`5.3` (Query Resolution TLA+), `R-VERIF-14.1` (Query Lifecycle/Receipts/Stall-Kick) |
| [specs/d3d9/recorder/requirements.md](../d3d9/recorder/requirements.md#formal-verification-contracts-r-verif-15-f-rec-1) | `F-REC-1.1`–`1.2` (`DrawSnapshotCache` Non-Interference & UP Post-Draw Stream Reset Isolation), `R-VERIF-15.1` (V2 Chunk Validator) & PE Recorder/StateBlock TLA+ |
| [specs/d3d9/wsi/requirements.md](../d3d9/wsi/requirements.md#formal-verification-contracts-r-verif-39) | `R-VERIF-39.1`–`39.2` (`PresentParameters`/`ResetEx`), Present/WSI TLA+ & `F-WSI-1.*` surface-lifecycle link |
| [specs/backend/requirements.md](../backend/requirements.md#15-formal-verification-contracts-domain-owned) | `F-BACK-1.1`–`1.3` (MRT Blend/PSO Key/`MULTISAMPLEMASK`/A2C), `F-BACK-3.1`–`3.4` (Texture Promotion Lattice, Present ADT & Heap Reclaim), `F-BACK-4.1`–`4.2` (Dual-Path PSO Key Non-Interference & Archive Isolation), `R-VERIF-18` (Coords/Rasterizer/`VPOS`), `R-VERIF-23` (Vertex/Instancing), `R-VERIF-24` (Sampler), `R-VERIF-33` (Depth/Stencil) |
| [specs/backend/surface-ops/requirements.md](../backend/surface-ops/requirements.md#formal-verification-contracts-r-verif-38) | `R-VERIF-38.1`–`38.2` (`StretchRect`/`Clear`/Viewport/Scissor) |
| [specs/backend/memory-lifetime/requirements.md](../backend/memory-lifetime/requirements.md#formal-verification-contracts-r-verif-2-r-verif-3-r-verif-10-r-verif-13) | `R-VERIF-2.*` (Command Queue/Shared-Ring TLA+), `R-VERIF-3.*` (Resource Lifetime/Versioning TLA+), `R-VERIF-10.*` (5 Ring Families Lean 4), `R-VERIF-13.*` (Unbounded Lifetime/Waterline/ABA) |
| [specs/backend/direct-wire-encode/requirements.md](../backend/direct-wire-encode/requirements.md#formal-verification-contracts-domain-owned) | `F-BACK-2.1`–`2.4` (Indexed Draw Bounds/`BaseVertex`/`StageIn`/Instancing), `F-BACK-5.1`–`5.2` (Flat Opcode Codec Round-Trip/WoW64 Framing & Mid-Chunk Multi-CB Split Refinement), `R-VERIF-4.*` (Encoder Lifecycle), `R-VERIF-7.*` (Wire/Replay Acceptance), `R-VERIF-11.*` (State/Binding Shadow/PSO Memo/Dirty Masks) |
| [specs/backend/pass-lowering/requirements.md](../backend/pass-lowering/requirements.md#formal-verification-contracts-r-verif-12) | `R-VERIF-12.1`–`12.3` (Pass Store Elision, Cross-Chunk DAG, TBDR Fusion & Explicit Barriers) |
| [specs/tracing/requirements.md](../tracing/requirements.md#19-formal-verification-contracts-domain-owned) | `F-TRACE-1.1`–`1.3` (Observer Non-Interference, Causality Monotonicity & Evidence Retention Conservation) & Tracing TLA+ |
| [specs/winemetal/requirements.md](../winemetal/requirements.md#21-formal-verification-contracts-domain-owned) | `F-WSI-1.1`–`1.3` (Deterministic Adapter Selection & Quiescent Exactly-Once Surface Lifecycle), `R-VERIF-3.5` (`WireObjectRegistry.tla`) & Bridge ABI Lockstep |
| [specs/configuration/requirements.md](../configuration/requirements.md#3-formal-verification-contracts-domain-owned) | `F-CFG-1.1`–`1.2` (Five-Tier Option-Override Monoid, Namespace Partition & Snapshot Immutability) |

---

## 6. Verification Evidence

**R-VERIF-6.1** TLC MUST finish exploration of each positive configuration
at its declared bounds without safety or temporal violations. A negative
control MUST exhibit the intended violation for its named property.
An unrelated failure, timeout or incomplete exploration MUST NOT qualify.

**R-VERIF-6.2** The TLC model parameters (ring size, inflight limit,
etc.) must be documented with their production counterparts so reviewers
can assess coverage.

**R-VERIF-6.3** Each C++ implementation of a verified subsystem must
include debug-mode assertions (`DXMT9_ASSERT`) for every safety invariant
in the corresponding TLA+ spec. The assertions must reference the TLA+
invariant name in a comment.

**R-VERIF-6.4** Evidence for a stateful rendering optimization must be recorded
as a layered promotion bundle: semantic/reference contract; bounded formal or
exhaustive transition evidence; model-to-code isomorphism or shared-predicate
tests; deterministic GPU-visible evidence when applicable; then supervised wild
correctness and performance evidence. Missing layers and deliberately unmodeled
observables must be recorded in the owning `gap.md`; no later layer silently
substitutes for an earlier one.

**R-VERIF-6.5** The chosen verification mechanism must match the claim and name
its finite domain. Exhaustive native tests enumerate every input/state tuple in
a declared bounded domain while executing the production pure predicate. TLA+
and TLC verify reachable state transitions, interleavings, safety, and liveness
in a finite abstract protocol. dxmt9 does **not** adopt a standalone
general-purpose SMT or deductive-solver formal verification pillar (such as
Dafny/Boogie or hand-authored SMT constraint models), nor does it adopt
heavyweight upstream LLVM **Alive2 (`alive-tv`)** (due to Apple AIR dialect
mismatch, FP SMT timeouts, and LLVM toolchain build cost). Unbounded proofs
belong to Lean 4 (`R-VERIF-17`, `21`, `22`) and bounded concurrency/temporal
checks belong to TLA+/TLC. Optional solver-backed checks are restricted
strictly to lightweight Python **`z3-solver`** (zero LLVM dependency) for
(a) opt-in Ephyra-paired `dxmt9::ir` integer/bitvector/swizzle/write-mask/DCE
translation validation (`R-VERIF-8.14`) and (b) bitfield cache-key collision
(`UNSAT`) checks. Such checks prove equivalence or non-collision only within
their modeled bitvector/mask assumptions; they do not prove universal pass
soundness across all shaders, FP/fast-math behavior, Metal behavior, final
pixels, runtime scheduling, or performance economics. A lane must not cite one
method as evidence for a claim owned by another without an explicit refinement
link.

`R-VERIF-6.6` is retired with the full-frame tape reference provider.

**R-VERIF-6.7** PE recorder settlement evidence must include one bounded
composition model that crosses append-capacity, emitter rollback, accepted
record sealing, bridge-effect disposition, every capture disposition, pending-reference
drain, alias-before-parent destruction, builder reset, warm-retainer advance,
emitter acceptance, every production CapacityPost outcome, discard, and
successful device-reset recovery. The evidence must bind generated production
rows or production-used pure predicates. Its semantic state-write projection
must conserve category/key/value/ordinal-qualified pending tokens exactly. The
heterogeneous generic append envelope must issue a producer-qualified source
ordinal before capacity settlement and, after acceptance, synchronously bind
exact payload bytes plus every qualified handle identity to the exact record
ordinal and represented byte range. Its complete producer inventory must
generate the bounded formal family table. A disabled observer retains no
ledger and may pay only its nullable-owner branch; record type, byte size,
count, or a hash without collision proof remains an invalid surrogate semantic
token. The bundle must include independent expected
counterexamples for retrying an effect-unknown bridge failure, consuming an
unattempted capacity-pre record, retracting capture after command acceptance,
and resetting before drain completion.
Capacity-pre success must settle an already-full builder across that complete
sequence before the proposed emitter may consume its token. Any liveness claim
must be limited to fair internal progress after successful settlement, not
retry/failure outcomes controlled by the environment.

The same evidence bundle must include a repeated StateBlock value model over at
least two category-qualified tracked values and one untracked category for two
or more Capture/Apply cycles. It must prove frozen tracked-set preservation,
successful Capture refresh, pre/backend failed Capture preservation, live
mutation between Capture and Apply, untracked isolation, latest-snapshot Apply
publication only on success, pre-effect Apply preservation, and post-entry
Apply fail-stop. Abstract
cardinality does not replace native fake-COM evidence for exact per-slot
AddRef/Release/transfer multiplicity.

**R-VERIF-6.8 (Temporal obligations)** For each progress claim the owner
MUST identify the trigger, identity or generation, terminal observation,
permitted cancellation, fairness assumptions and external dependencies.
Check the safety of every intermediate state separately. A bounded trace,
successful poll or watchdog deadline alone MUST NOT establish eventual progress.

**R-VERIF-6.9 (Temporal controls)** A new or changed progress obligation MUST
have a reachable trigger, a positive check and a negative control that exposes
the intended loss of progress. Bind the distinguishing transitions to
production actions and retain the bounds, configuration, checker identity,
revision, result and counterexample for review.

---

*(Section 7, Data-Oriented / DXMT Merge Acceptance `R-VERIF-7.1`–`7.5`, has been
relocated to [specs/backend/direct-wire-encode/requirements.md](../backend/direct-wire-encode/requirements.md#wire-layout-deterministic-observation--dxmt-acceptance-r-verif-7175)
per `R-VERIF-41.1`.)*

---

## 8. Optional property testing, fuzzing and cost search

Traceability: `R-VERIF-1.5`–`R-VERIF-1.8`, `R-BACK-2.9`, `R-BACK-45.14`

**R-VERIF-8.1 (Discovery scope)** Offline campaigns MAY use seeded generation,
coverage feedback or deterministic cost feedback. They MUST report which
mechanism actually selected inputs, including manual selection. The external
Ephyra reference and the local drivers have separate identities. Successful
discovery runs MUST NOT substitute for bounded refinement, production binding,
GPU readback or concurrency tests. Native property tests remain independent
of this opt-in toolchain.

**R-VERIF-8.2 (Toolchain and default-build isolation)** Ephyra integration must
live in an opt-in location (`tests/verification/fuzz/`) isolated from the default Meson
build and `meson test` suite so normal native and cross-Wine builds never
require a Rust/Cargo toolchain or coding-agent execution. The C++ codebase may
expose only thin, deterministic C-ABI harness libraries compiled with LLVM
source-based coverage instrumentation (`-fprofile-instr-generate` /
`-fcoverage-mapping`) behind an explicit opt-in Meson option.

**R-VERIF-8.3 (Deterministic oracle and target scope)** Every Ephyra harness
target must execute a deterministic property or differential oracle directly
over production C++ code without sleeps, Wine/Rosetta execution, or live
wall-clock/GPU-timing dependencies. Primary target classes are:
- stateful single-pass wire/encode pipelines (such as `DirectMetalEncoder` under
  `R-BACK-45.x` checked differentially against a serial fake-backend reference
  interpreter over generated V2 command-chunk sequences),
- V2 command-chunk wire validation and pre-effect ingress rejection
  (`R-BACK-2.9`, `R-BACK-45.5`),
- D3DBC-to-MSL/SSA-IR shader translation, FFP state-lowering invariants, and
  optional lightweight Z3 translation validation of SSA IR bitvector/mask
  optimization passes (zero LLVM/Alive2 dependency, `R-VERIF-8.14`), and
- deterministic buffer rename-ring and `NOOVERWRITE`/`DISCARD` sequence
  invariants.

**R-VERIF-8.4 (Traceability and explicit exclusion boundary)** Every Ephyra
property must cite the specific `R-BACK-*`, `R-CORE-*`, or TLA+ invariant it
exercises on concrete C++ code and must explicitly state what it does not prove
(including arbitrary C++ atomic memory order, real multi-thread scheduling
races, Metal driver execution, and final GPU pixel output unless paired with a
separate deterministic GPU readback fixture).

**R-VERIF-8.5 (Counterexample graduation to permanent native regressions)** Any
reproducible production defect or invariant violation discovered by an Ephyra campaign MUST
be minimized to a deterministic seed or concrete fixture (e.g., a minimal wire
blob or state sequence) and added to the permanent `tests/native/` Meson suite
(and, when GPU-visible behavior is affected, to `shader_runner_dxmt9`) before
the defect is marked fixed. Normal `meson test` runs must preserve every
discovered regression guard without executing Ephyra. If the oracle itself
is wrong, justify the correction from independent contract evidence and
retain a regression at the harness boundary. Do not register a false
positive as a production counterexample.

**R-VERIF-8.6 (Normalized upstream and campaign provenance)** Ephyra integration
must separate and machine-record two provenance tiers using closed enumerations
aligned with `R-TEST-9.1`:
- **Upstream tool provenance** (`[upstream]` in `tests/verification/fuzz/MANIFEST.toml`):
  `upstream_url`, pinned `upstream_commit` (full git SHA), `license = "MIT"`,
  `license_scope` (`external-not-vendored | third-party-mit`), and `notice_path`
  when vendored or mirrored.
- **Campaign and seed provenance** (`[[campaign]]` / `[[seed]]` in
  `tests/verification/fuzz/MANIFEST.toml`): `campaign_id`, `dxmt9_commit`,
  `ephyra_commit`, `target_id`, `build_flags` (coverage and sanitizer flags),
  `oracle_kind` (`differential-serial-fake-metal | invariant-tla-mirror |
  parser-memory-safety | cost-budget-invariant`), `coverage_before`,
  `coverage_after`, `counterexample_sha256`, `oracle_date` (`YYYY-MM-DD`), and
  `graduated_regressions`.

**R-VERIF-8.7 (Machine-readable manifest and pure-Python audit gate)**
`tests/verification/fuzz/MANIFEST.toml` must inventory every Ephyra target, retained
campaign receipt, and minimized seed under `tests/verification/fuzz/` with explicit status
(`planned | active | graduated | retired`), requirement IDs, and TLA+ invariant
references. Adding, removing, or renaming a target or committed seed without
atomically updating `tests/verification/fuzz/MANIFEST.toml` must fail a pure-Python
manifest audit (`scripts/check/check_ephyra_manifest.py`) runnable inside the
default `meson test` suite with zero Rust/Cargo dependency.

**R-VERIF-8.8 (Oracle independence and bidirectional graduation traceability)**
Consistent with `R-TEST-9.4`, an Ephyra property must never treat the system
under test's own unverified output as its oracle; differential targets must
compare against an independent serial reference interpreter, mathematical/ABI
specification, or TLA+-derived invariant. Every graduated regression in
`tests/native/` (or adversarial benchmark workload under `R-BENCH-8.2`) must
carry a machine-readable provenance comment citing its originating
`campaign_id` and minimized seed SHA-256, and `tests/verification/fuzz/MANIFEST.toml` must
link back to that file; stale or dangling links are audit failures.

**R-VERIF-8.9 (Committed artifacts versus local scratch boundary)** Only
`tests/verification/fuzz/MANIFEST.toml`, compact normalized campaign receipts, target
definitions/generators, and minimized counterexample or adversarial perf seeds
may be committed to git. Raw LLVM `.profraw`/`.profdata` profiles, transient
hill-climbing logs, and unminimized corpus dumps must stay untracked and
gitignored.

**R-VERIF-8.10 (Deterministic performance-invariant properties)** Ephyra
properties may assert deterministic, timing-independent architectural cost and
budget invariants against production C++ code—including zero warm-path heap
allocations (`R-BACK-2.3`), bridge-op and compatibility-fallback budgets
(`R-BENCH-2.3`–`2.5`), bounded redundant Metal binds relative to dirty bits
(`R-BACK-45.9`), zero spurious render-pass splits when active-pass hazards are
clean (`R-BACK-45.11`), zero `ChunkSlot`/Replay activity on `R-BACK-45.x`, and
absence of super-linear handle/state scan cliffs. Seeds that
maximize cost counters or expose worst-case churn may be frozen and graduated
into the clean release benchmark suite (`R-BENCH-8.1`–`8.5`), but timing from a
coverage-instrumented or sanitizer-enabled Ephyra run must never be reported as
benchmark performance evidence (`R-BENCH-1.3`).

**R-VERIF-8.11 (Cost objectives)** A cost hunt over native or Ephyra cases
MUST define a work unit, counter scope, eligible workload class and baseline
or independent bound. Rank only semantically correct cases. Preserve raw
counts and use a positive, input-derived denominator or a same-input delta
to control for size. A high score alone MUST NOT fail a correctness test.

**R-VERIF-8.12 (Feedback and reduction)** A search described as cost-guided
MUST use retained high-cost cases to select subsequent inputs. Track each
objective separately and reproduce its declared excess after reduction
with the same workload constraints. Retain the original and reduced scores,
reference results and replay identity under the [campaign rules](../tests/requirements.md#evidence-selection-and-regression-coverage).

**R-VERIF-8.13 (Finding disposition)** A violated semantic invariant or
specified cost limit MUST become a deterministic regression under its owning
contract. A valid stress case MAY graduate for [separate timing](../benchmarks/requirements.md)
with its provenance. Neither a diagnostic maximum nor an instrumented run
establishes an application bottleneck.

**R-VERIF-8.14 (Optional Ephyra + lightweight Z3 IR/key validation, zero LLVM/Alive2)**
Shader SSA IR optimization passes (`dxmt9::ir` / `dxmt9_shader_ssa_opt.cpp`,
`R-VERIF-28`) and bitfield cache keys MAY be checked with an optional
lightweight Python **`z3-solver`** oracle (zero LLVM/Alive2 dependency):
- **Program vs. data split:** Ephyra valid-IR generators explore `dxmt9::ir`
  (`dxmt9_shader_ssa_opt.cpp`) and shrink counterexamples, while optional
  Python `z3-solver` checks direct `dxmt9::ir` `src -> tgt`
  integer/bitvector/swizzle/write-mask/DCE equivalence (invoked only when a
  pass rewrites IR) or bitfield cache-key collision (`UNSAT`) without exporting
  to upstream LLVM IR or building Alive2 (`alive-tv`).
- **Toolchain isolation:** Standalone SMT pillars and upstream LLVM Alive2
  are not adopted (`R-VERIF-6.5`). `z3-solver` MUST remain optional
  dev/test-only, excluded from default native and cross-Wine Meson builds, and
  never linked into `d3d9.dll`, `winemetal_dxmt9.dll`, or `winemetal_dxmt9.so`
  (`R-VERIF-8.2`).
- **Domain focus & explicit exclusions:** Restricted to integer/bitvector,
  lane/swizzle, write-mask, boolean/predicate, DCE, constant-folding passes,
  and bitfield cache keys (`StageAirCacheKey`, `packDirectSamplerKey`,
  `PipelineKey`). IEEE-754/fast-math FP, Apple AIR intrinsics, universal pass
  soundness, AGX spills, and final pixels remain outside Z3 claims and stay
  owned by Lean 4 `OptSemantics` (`R-VERIF-28`), offline AGX disassembly
  (`R-VERIF-9`), and MSL↔AIR / Metal GPU oracles (`R-VERIF-21`).
- **Provenance & graduation:** Graduate every reproducible misoptimization or
  key collision into a minimized, toolchain-free regression in `tests/native/`
  (`R-VERIF-8.5`–`8.8`).

**R-VERIF-8.15 (Discrete structural cost policy screening)**
Policy screening over chunk-cut, query-flush, spin-wait, rename-ring, and
deferred-CB knobs MUST execute deterministically against production C++ call
sites (never Python re-implementations of abstract Lean helpers) across
orthogonal synthetic workload families (`heavy_occlusion`, `cpu_bound_discard`,
`pass_fusion_sensitive`, `micro_burst_poll`, and `tiny_chunk_readback`) under
`tests/verification/hunt/`. Screening MUST enforce the semantic oracle and hard
invariants (`query_underflush_events == 0` and zero warm-path C++ heap
allocations per `R-VERIF-8.10`) before reporting exact paired structural deltas
(chunk cuts, wake/sync doorbells, state/constant re-emission,
`D3DLOCK_DISCARD` copy bytes, render-pass opens, lost store elisions, CB
commits, elided zero-work CBs, query wait record distance, and deterministic
spin-window budget sums with zero wall-clock sleeps) in
`dxmt9.structural-screen.v1`. Structural counts MUST NOT substitute for clean
release benchmark timing (`R-VERIF-8.10`, `R-BENCH-1.3`); detailed contract in
[policy-screening spec](policy-screening/spec.md).

**R-VERIF-8.16 (Offline time-axis break-even and regime sensitivity screening)**
An optional non-gating time-axis sensitivity screener MAY live strictly under
`experiments/analysis/policy-screening/` (never inside `tests/` PASS/FAIL
correctness gates or `src/` builds), consuming `dxmt9.structural-screen.v1`
deltas from `R-VERIF-8.15` and sweeping explicit bounded uncertainty intervals
for host/runtime timing parameters to classify workload regimes
(`strictly_positive | regime_sensitive | strictly_negative | structural_veto`)
and expose break-even sign-flip boundaries in `dxmt9.sensitivity-screen.v1`.
The screener MUST NOT emit single-point `+-0.5%` to `+-1%` FPS optimization
claims, MUST NOT replay incomplete or observer-ON `engine.pftrace.raw.jsonl`
event joins as counterfactual chunk-split timelines
(`agents/rules/trace_perfetto.rules.md`), and MUST NOT substitute for matched
observer-OFF multi-title wild A/B measurements (`R-VERIF-1.8`). Detailed
contract in [policy-screening spec](policy-screening/spec.md).

---

## 9. Offline AGX Machine-Code Verification (Apple G13 Disassembly)

Traceability: `R-VERIF-1.7`, `R-CORE-SHADER-8.12`, `R-CORE-SHADER-8.3`

**R-VERIF-9.1 (Verification role and non-substitutable boundary)** Offline
Metal-to-AGX disassembly (`subprojects/applegpu/`, BSD-3-Clause) is an
analytical compiler-shape verification layer positioned between source-contract
tests (`R-CORE-SHADER-8.1`–`8.2`) and runtime GPU/Xcode evidence
(`R-VERIF-1.7`–`1.8`, `R-CORE-SHADER-8.3`). It inspects compiled
`MTLBinaryArchive` payloads to verify whether Apple's Metal compiler preserves
intended backend shapes (zero `sp` stack spills, uniform prolog promotion,
absence of unconditional `sample_mask`/`zs_emit`, scalar SFU/`.sat`, and FP16
instruction emission). It does not prove D3D9 pixel correctness, runtime cache
or bandwidth behavior, or non-G13 hardware extensions, and must never substitute
for `shader_runner_dxmt9`, Wine conformance, or Xcode GPU encoder counter gates.

**R-VERIF-9.2 (Build, license, and upstream pin isolation)** The vendored
`dougallj/applegpu` artifacts must reside unmodified under
`subprojects/applegpu/` with verbatim `LICENSE`, `NOTICE.dxmt9`, and
`PINNED.md` recording the upstream URL, commit SHA, and per-file SHA-256
digests. It must be configured only for native macOS dev/test verification,
never on Windows/cross builds, and never linked into `d3d9.dll`,
`winemetal_dxmt9.dll`, or `winemetal_dxmt9.so`. A pure-Python pin audit
(`scripts/check/check_applegpu_pin.py`, Meson test `dxmt9-applegpu-pin`) must
fail immediately on any digest, commit, or notice mismatch.

**R-VERIF-9.3 (Manifest, disk parity, and live-emitter parity)**
`tests/native/shader/agx/MANIFEST.toml` must inventory upstream provenance
(`upstream_commit`, `license = "BSD-3-Clause"`,
`license_scope = "third-party-bsd3-dev-only"`), explicit policy exclusions,
every committed control fixture under `tests/native/shader/agx/fixtures/`, and
every live dxmt9 case emitted by `dxmt9-agx-case-emitter`. Pure-Python audit
`scripts/check/check_shader_agx_manifest.py` (Meson tests
`dxmt9-shader-agx-manifest-check` and `dxmt9-test-check-shader-agx-manifest`)
must enforce closed enums, SHA-256 disk parity for fixtures, emitter case-ID
parity when `--emitter` is supplied, and retention of at least one active
negative spill control and one active live production case.

**R-VERIF-9.4 (Positive and negative controls on production shader paths)** The
live AGX audit (`dxmt9-shader-agx-audit`) must execute against both:
- committed MSL controls covering stack spill (`stack_store`/`stack_load >= 1`),
  FP16 retention (`fmadd16` / `r*l`), and alpha-test `sample_mask` emission; and
- live MSL generated directly by `dxmt9::drawshader::makeDrawShaderSource` +
  `resolveVSOutLayoutForShaderPair` (`dxmt9-agx-case-emitter`), including DEF
  + relative-addressed vertex shaders (zero stack ops), opaque scalar SFU/`.sat`
  shaders (zero `sample_mask`/`zs_emit`), alpha-tested shaders (`sample_mask >= 1`),
  and opaque FFP pairs.

**R-VERIF-9.5 (Normalized provenance receipt)** Every manifest audit run must
verify the upstream pin (`check_applegpu_pin.py`) and manifest parity
(`check_shader_agx_manifest.py`) before compilation, and emit a normalized JSON
receipt (`dxmt9.agx_audit_receipt.v1`) recording `dxmt9_commit`,
`applegpu_commit`, `applegpu_pin_verified`, `manifest_sha256`, host GPU
provenance (`device_name`, `gpu_family`, `is_apple_gpu`, `macos_version`), and
per-case MSL/archive SHA-256 digests, requirement/exclusion tags, extracted
instruction metrics, and assertion outcomes.

**R-VERIF-9.6 (Host capability gating)** On hosts without an Apple Silicon Metal
device (such as headless CI or non-Apple GPUs), `dxmt9-shader-agx-audit` must
probe host capabilities and exit with Meson skip status (`77`) while leaving
`dxmt9-applegpu-pin`, `dxmt9-shader-agx-manifest-check`, and
`dxmt9-test-check-shader-agx-manifest` unconditional. On Apple Silicon hosts
with Metal available, skipping is forbidden and every active manifest case must
compile, disassemble, and pass its bounds.

---

## 10. First-Class Formal Verification Architecture, Meta-Spec Boundary & Orchestration

**R-VERIF-41.1 (Verification meta-spec vs. domain-owned formal contracts & `F-<DOMAIN>-*` prefix)**
`specs/verification/` MUST contain verification meta-specifications only:
methodology, evidence ladders (`R-VERIF-1.5`–`1.8`, `R-VERIF-6.*`), workspace
and manifest schemas, `generator` ↔ `generated` contracts, formal-binding
conventions, fuzz/hunt/AGX provenance, thin orchestration, and CI strictness.
New domain-specific formal verification contracts, invariants, model mappings,
and explicit exclusions MUST live in their owning `specs/<domain>/`
(`requirements.md`, `spec.md`, `gap.md`) and MUST use the independent formal
obligation prefix **`F-<DOMAIN>-<N>.<M>`** (for example `F-CORE-*`,
`F-QUERY-*`, `F-CAPS-*`, `F-SHADER-*`, `F-REC-*`, `F-BACK-*`, `F-WSI-*`,
`F-CFG-*`, `F-TRACE-*`), keeping functional requirements (`R-*`) and
meta-verification rules (`R-VERIF-*`) strictly orthogonal. Every `F-*`
obligation MUST cite the functional `R-*` requirement(s) it proves, declare its
proof/reflection mechanism (`Lean 4`, `TLA+`, `generated/` reflection, or
differential oracle), and fix explicit exclusions. Legacy domain chapters
relocated out of this tree (`§2`–`5`, `§7`, `R-VERIF-2`–`5`, `7`,
`10`–`16`, `18`–`20`, `23`–`40`) MUST retain their existing `R-VERIF-*` IDs
unchanged.

**R-VERIF-41.2 (Top-level `formal/` workspace as single source of truth)**
Executable formal specifications and code-generation sources MUST be separated
from pure-Markdown `specs/` into a single first-class top-level `formal/`
workspace:
- `formal/MANIFEST.toml`: single source of truth mapping each domain to its
  `F-*` / legacy `R-VERIF-*` formal obligations (and proved `R-*`
  requirements), Lean modules, TLA+ safety/progress/negative-control configs,
  generated headers, binding tests, and explicit exclusions.
- `formal/lean/`: unified Lake package (`Dxmt9*` proof/oracle/validator suites
  and `Dxmt9Semantics/Codegen/`).
- `formal/tla/`: domain-partitioned TLA+ models (`MANIFEST.toml`, safety/
  progress/negative-control `.cfg`s, companion `*_Proofs.tla` TLAPS proofs, and
  transitional `formal/tla/generated/` helper tables).
- `formal/specs/`: machine-readable API/constant tables (such as
  `d3d9_api_constants.toml`) feeding both Lean and C++ generators.
- `formal/generator/`: formal↔code generator drivers and zero-drift checkers.
- `formal/prove.py`: proof-layer runner for Lean 4 (build, static scan,
  core-only axiom audit, statement pins), TLC (safety, progress, named negative
  controls), and TLAPS (unbounded inductive safety proofs).

`specs/` MUST hold durable Markdown specifications only (no Lake build trees,
executable proof packages, or `.tla` model sources).

**R-VERIF-41.3 (`generator` ↔ `generated` symmetry & unidirectional dependency DAG)**
Dependencies across the repository MUST form a strict acyclic flow:
`specs/ -> formal/ -> src/ -> tests/`.
- Formal-to-code generation sources MUST live under `formal/generator/` and
  `formal/lean/Dxmt9Semantics/Codegen/`; `src/` MUST NEVER depend on `tests/`.
- Checked-in Lean-generated C++23 `constexpr` reflection headers MUST follow
  symmetric `generated/` naming inside their owning architectural boundary:
  `src/d3d9/{pe,wire}/generated/` and `src/util/config/generated/` (PE-safe,
  strictly free of Metal/ObjC++ APIs), plus
  `src/dxmt9/{metal_base,metal,shader,tracing}/generated/`.
- Transitional C++→TLA+ extracted helper tables MUST emit into
  `formal/tla/generated/` until replaced by formal-first generation.
- `scripts/codegen/` remains strictly reserved for Wine bridge C ABI codegen
  sourced from `include/dxmt9/device_c.h`.
- Every checked-in file under `generated/` MUST pass byte-exact drift checks
  against its `generator/` source.

**R-VERIF-41.4 (Domain-centric `tests/native/<domain>/` vs. `tests/verification/`)**
Test ownership MUST separate domain-scoped checks from cross-cutting
formal-bound verification and test-input generation:
- `tests/native/<domain>/` mirrors `src/` 1:1 and owns traditional unit tests,
  single-domain property-based tests (`*_prop_spec.cpp`), and domain GPU
  oracle specs (`*_gpu_spec.mm`).
- `tests/verification/` splits cross-cutting formal-bound verification into
  four non-overlapping pillars:
  - `tests/verification/seeds/` — reviewed workload profiles/provenance
    (`profiles/`), formal-derived trace/schedule seed builders, deterministic
    shrinkers aligned with `Dxmt9Reduction`, canonical `dxmt9-v1` replay
    format, and scenario-hit coverage matrices (`require_hits!`).
  - `tests/verification/property/` — valid-grammar formal-bound verification:
    Lean executable oracle ↔ C++ differential specs, cross-domain C ABI
    model-bound PBT (e.g., `direct_state`, `direct_encoder`,
    `pass_store_elision`, `query_lifecycle`), and TLC counterexample
    projection/replay.
  - `tests/verification/fuzz/` — malformed/adversarial mutation fuzzing
    (truncation, overlap, count overflow, invalid opcodes/handles, coverage
    feedback, sanitizer lanes) asserting pre-effect rejection and memory
    safety, plus minimized graduated `seeds/` and `MANIFEST.toml`.
  - `tests/verification/hunt/` — deterministic cost-guided and temporal
    schedule search over valid workloads, capture workload-shape comparison,
    and worst-case stress-seed graduation.

**R-VERIF-41.5 (Formal-binding convention)**
Model-bound pure C++ headers under `src/` MUST carry a machine-parseable
`@formal-binding` anchor comment referencing their `formal/MANIFEST.toml` domain,
Lean module, and/or TLA+ model, paired with `DXMT9_ASSERT` checks for safety
invariants (`R-VERIF-6.3`). The manifest audit MUST fail on dangling anchors,
unregistered `formal/` models, or missing `generated/` drift checks.

**R-VERIF-41.6 (Layer-owned runners and thin cross-layer orchestration)**
Each architectural pillar MUST own its native runner without introducing a
second top-level `harness/` directory (preserving `experiments/` and
`specs/experiments/harness/` for the 8-stage wild experiment pipeline):
- `formal/` owns `formal/prove.py` and `formal/generator/`.
- `tests/` owns Meson suites and `tests/verification/{seeds,property,fuzz,hunt}/`
  drivers.
- `experiments/` owns `CATALOGUE.toml` and wild app/benchmark execution.

Cross-layer orchestration MUST live solely in a thin facade — `.mise.toml`
(`mise run verify:*`) delegating to `scripts/verify/` — which reads
`formal/MANIFEST.toml` and exposes `plan`, `prove`, `generate`, `bind`, `hunt`,
`unit`/`gpu`/`conformance`/`wild`, `gate` (emitting a normalized Verification
Receipt JSON), and `matrix` (`R-* <-> formal <-> generated <-> tests <-> wild`).
`scripts/verify/` MUST delegate rather than duplicate runner logic.

**R-VERIF-41.7 (Strict CI and zero silent toolchain skips)**
Local developer runs MAY exit with Meson skip status (`77`) when optional
toolchains (`lake`, TLC) are absent, but strict/CI invocations (`--strict`)
MUST fail instead of silently skipping when Lean 4, TLC, or `generated/` drift
verification is required. CI MUST install pinned Lean 4 and Java/TLC toolchains
so proof builds, axiom audits, and `generator` ↔ `generated` drift checks run
unconditionally.

---

## 11. Lean 4 Hygiene, Differential Oracles & `constexpr` Reflection Meta-Contracts (`R-VERIF-17`, `21`, `22`)

These cross-cutting meta-requirements govern all Lean 4 theorem modules and
generated C++23 reflection headers across every owning domain:

- **R-VERIF-17.1 (Pure Lean 4 hygiene & differential binding)**:
  All Lean 4 packages MUST use `Init`/`Std` only (zero `Mathlib`, zero network
  fetches, zero `sorry`/`admit`/custom axioms, `-DwarningAsError=true`), pass
  core-only `#print axioms` auditing (`propext`, `Classical.choice`,
  `Quot.sound` only), stay strictly dev/test-only (never linked into runtime
  DLL/SO binaries), and export executable differential oracles checked against
  production C++ implementations.
- **R-VERIF-17.2 (Explicit formal exclusions)**:
  Lean 4 proofs and bounded TLA+ models DO NOT prove ARM64/x86 weak-memory
  reordering, OS thread scheduling fairness, Metal driver internals, IEEE-754
  ULP rounding, concrete GPU pixels, or wall-clock performance.
- **R-VERIF-17.3 (Runtime-executable vs. proof-module separation)**:
  Executable `lean_exe` targets (`*ValidatorMain`, `*OracleMain`,
  `*CodegenMain`) MUST import only executable definition, language, parser, and
  checker modules (`*Defs`, `*Core`, `*Lang`, `Parser`, `BitcodeDecode`,
  `BitcodeVerify`, and equivalent runtime helpers) and MUST NOT transitively
  import proof-only modules (`*Proofs`, `*Lemmas`, `*Sound`,
  `NegativeControls`, `AxiomAudit`, `StatementsAudit`), ensuring proof-only
  edits do not trigger C codegen or binary re-linking and proof `.c.o` object
  files are excluded from runtime executables. Metaprogramming `import Lean`
  dependencies (such as `Dxmt9Semantics/Codegen/CppExtract.lean`) MUST remain
  isolated to codegen-only executables and MUST NOT be transitively imported
  by runtime validators or differential oracles. Verification tooling
  (`formal/prove.py` and Lake link-graph auditing) MUST verify that every
  runtime `lean_exe` target's transitive import and `.rsp` link closure
  excludes proof-only modules.
- **R-VERIF-17.4 (Headline theorem signature pin — `StatementsAudit`)**:
  Alongside core-only `#print axioms` checks (`AxiomAudit.lean`), every Lean 4
  verification package MUST maintain a proof-only `StatementsAudit.lean` module
  that type-checks exact pinned signatures (explicit typed assertions matching
  the full statement) for all headline soundness, preservation,
  non-interference, bounded-loop equivalence (`Fin.foldl`/fixed-width ↔
  abstract spec), and reflected FSM safety theorems so refactors cannot silently
  strengthen hypotheses, drop conclusions, or make a headline theorem vacuous
  while `AxiomAudit.lean` still passes. `StatementsAudit.lean` MUST NOT be
  imported by `lean_exe` runtime targets and MUST be elaborated unconditionally
  by `formal/prove.py --lean` and `dxmt9-verify-lean-*` gates (failing hard
  under `--strict` / CI).
- **R-VERIF-21.1–21.3 (Three-layer semantic verification triad)**:
  API-semantic translation proofs MUST combine (1) independent `Sem_D3D9` →
  `Translate` → `Sem_Metal` Lean 4 commutative theorems, (2) executable Lean
  oracle ↔ C++ differential specs (`dxmt9-semantics-lean-differential-spec`),
  and (3) Apple Silicon Metal GPU hardware grounding
  (`dxmt9-semantics-metal-gpu-oracle-spec`, `shader_runner_dxmt9`).
- **R-VERIF-22.1–22.4 (Lean-first `constexpr` reflection codegen & zero-drift gate)**:
  Finite total D3D9→Metal decision tables and closed ADT accessors MUST be
  generated directly from proved Lean 4 functions (`dxmt9-semantics-codegen`)
  into checked-in, zero-overhead, boundary-safe `*.generated.hpp` headers
  verified byte-exact by `formal/generator/generate.py --check --lean --strict`
  inside `dxmt9-verify-lean-semantics` (Tier 1 reflection LUT/ADT, Tier 2
  executable differential oracles, Tier 3 GPU grounding).
- **R-VERIF-22.5 (Kernel-driven POD `struct` & closed `enum class` reflection)**:
  `CppExtract.lean` MUST emit standard-layout POD `struct` aggregates (with
  default member initializers), closed `enum class` declarations (with explicit
  unsigned underlying types), and trivial POD tagged effect structs
  (`{ Tag tag; Payload payload; }`) directly from Lean kernel `structure` /
  `inductive` definitions rather than duplicated manual C++ mapping strings in
  `Codegen/*.lean` (manual overrides remain restricted to pre-existing external
  or evolving internal C++ enums). New reflected APIs MUST NOT expose `>= 4`
  flat `bool` parameters or untyped integer action ordinals where a reflected
  input `struct` and closed `enum class` / tagged effect POD apply (see
  [cpp-reflection/spec.md](cpp-reflection/spec.md)).
- **R-VERIF-22.6 (Bounded iteration & pure FSM `step` extraction)**:
  Deterministic bounded folds/scans (`Fin.foldl`, fixed-bound countdown loops,
  and bounded slice/array scans) MUST compile to explicit non-recursive `for`
  loops with zero heap allocation and exact Lean arithmetic semantics (zero
  C++ signed-overflow UB, zero-guarded division, explicit wrap/saturating
  casts). Stateful reflected policies MUST expose pure
  `step(State, Event) -> StepResult{NextState, Effect}` transitions uniting
  guards and state mutations in one proved Lean definition.
- **R-VERIF-22.7 (Shallow C++23 concept-constrained FSM shells & exhaustive effect dispatch)**:
  Reflected FSMs MUST be hosted behind a shallow (1-layer), `vtable`-free,
  `noexcept` C++23 policy shell (`FormalFsm<Model, EffectOps>`) that keeps
  `Model::State` private, exposes read-only state observation, routes all
  mutations through `dispatch(Event)` (`step` -> state update -> effect
  dispatch), and enforces exhaustive effect handling at compile time via
  C++23 `requires` concepts and `-Werror=switch` with NO silent `default:` arm
  swallowing valid enumerators. Production code and unit/differential tests
  MUST instantiate the same shell with production `EffectOps` vs. recording
  `MockOps`.
- **R-VERIF-22.8 (Zero-cost strong-typed domain tokens & hot-path/4-way-build guardrails)**:
  Distinct sequence and index domains (`ProducerSeq`, `SubmittedSeq`,
  `CompletedSeq`, `GpuWaterlineSeq`, slab indices) SHOULD use thin zero-cost
  tagged POD wrappers (`SeqId<Tag>`, `sizeof == sizeof(Raw)`, trivially
  copyable, explicit conversion) to prevent cross-domain mixups. Generated
  `src/d3d9/wire/generated/` headers and shared binding shells MUST stay free
  of Metal, ObjC++, `<windows.h>`, Lean runtime headers, heap allocation,
  `std::function`, virtual dispatch, RTTI, `std::variant`/`std::visit` on hot
  paths, and deep template metaprogramming, keeping ObjC++ (`.mm`) parsing and
  all four lockstep `-Werror` staging builds (`build/`, `build-x86_64-builtin/`,
  `build-win32-x64-builtin/`, `build-win32-x86-builtin/`) fast.
- **R-VERIF-22.9 (Explicit concurrency & TLA+ boundary)**:
  Lean C++23 reflection and binding templates cover deterministic
  single-threaded transforms, bounded scans, and pure FSM transitions only; they
  MUST NOT be cited as evidence for multi-thread interleaving, atomic memory
  ordering, lock ordering, OS scheduling fairness, or liveness. Those claims
  MUST remain exclusively with TLA+/TLC + TLAPS models under `formal/tla/`,
  audited concurrency primitive templates, and TSan/trace-replay verification.
- **R-VERIF-22.10 (Declarative header-unit compilation, shared symbol table & typed C++ AST)**:
  New and migrated reflection headers MUST be authored as declarative header
  compilation units (`dxmt9_cpp_header%` or an equivalent typed AST driver)
  backed by a header-scoped shared symbol table and typed C++ header
  AST/renderer (`CppDecl`, automatic `#include` inference) rather than
  assembling independent string-returning macro fragments inside `List String`
  templates. Within a header unit, `export_enum`, `export_struct`,
  `export_const`, and `export_fn` declarations MUST register into the unit's
  shared symbol table so subsequent declarations automatically inherit enum
  constructor mappings, structure constructor/field cast tables, intra-header
  `using` call mappings, and default return initializers without repeating
  string clauses. Standard `#include` directives (`<algorithm>`, `<array>`,
  `<cstdint>`, `<optional>`, `<span>`, `<string_view>`) MUST be inferred from
  rendered AST declarations (with explicit supplementary includes permitted
  only for legacy `raw_expr` LUT splices during migration). New boundary Lean
  `structure` definitions SHOULD prefer fixed-width integer types
  (`UInt8`/`UInt16`/`UInt32`/`UInt64`/`Int32`/`Int64`) where proof ergonomics
  allow to eliminate field-width overrides; existing `Nat`-based models MAY
  use declarative overrides during migration. Legacy `dxmt9_cpp_fn%` fragments
  remain supported during incremental per-header migration and MUST pass
  byte-exact `--check` zero-drift verification.
- **R-VERIF-22.11 (Extractor TCB defense: fixed-width kernel arithmetic & mandatory differential oracle)**:
  `CppExtract.lean` is an unverified Trusted Computing Base (TCB) translator
  from Lean kernel terms to C++23 source; its translation soundness MUST be
  defended by two mandatory rules. First, new reflected Lean kernel definitions
  (boundary structs, state records, bit-packing, and ring/mask arithmetic) MUST
  prefer fixed-width integer and bitvector types
  (`UInt8`/`UInt16`/`UInt32`/`UInt64`/`Int32`/`Int64`/`BitVec`) over unbounded
  `Nat` whenever overflow, shift width, or bit-width truncation is observable,
  minimizing `wide64` overrides and `Nat`-vs-C++ wrap mismatches (existing
  `Nat`-based kernels MUST retain explicit bounds/no-overflow proofs or
  guarded/saturating lowering). Second, every newly reflected function, bounded
  loop, or FSM `step` MUST be bound to an executable Lean oracle ↔ extracted
  C++ differential spec under `tests/verification/property/` exercising
  boundary inputs (`0`, `1`, max/near-max width, shift, division, and wrap
  edges) so extractor bugs cannot pass undetected.
- **R-VERIF-22.12 (Generated boundary layout & enum-cardinality static assertions)**:
  `dxmt9_cpp_header%` MUST emit compile-time `static_assert` invariants for
  reflected POD structs (`std::is_trivially_copyable_v<T>`,
  `std::is_standard_layout_v<T>`) and, when a struct or closed `enum class` is
  declared ABI-pinned across PE/Unix/Metal wire boundaries, MUST emit
  compile-time `sizeof(T)`, underlying-type, or enumerator-cardinality checks
  directly into the generated header so cross-boundary layout or enum ordinal
  drift fails compilation across all four lockstep `-Werror` builds.
