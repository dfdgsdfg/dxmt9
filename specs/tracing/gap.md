---
type: "Spec Gap"
title: "Detailed Performance Tracing Gaps"
description: "Existing observation primitives and missing integrated trace qualification."
tags: [specs, tracing, gap]
---

# Detailed Performance Tracing Gaps

Owns implementation/evidence status for [requirements](requirements.md) and
[spec](spec.md). This inventory distinguishes existing components from the
integrated contract; source presence is not a fresh runtime qualification.

The [requirement evidence matrix](#requirement-evidence-matrix) is the authoritative
code/test mapping. Implementation and platform qualification remain distinct.
Native SDK import, deterministic fixtures, and device smoke do not by themselves
qualify an unavailable external collector or establish negligible overhead.

Current DirectWire production wiring and its native Metal capture evidence are
recorded in [production path qualification](#directwire-production-path-qualification).
Historical Wine fixtures below do not by themselves qualify this newer path.

| Contract | Implementation | Qualification and remaining limits |
|---|---|---|
| R-HARN-TRACE-17.1–17.6 | Implemented: independent CPU/wait consumers, binary rows/endpoints, raw PE samples and population summaries, log-independent reports, direct structural SQL and selection provenance. | SDK-on/off and six deferred/async × dual/trace-only/unwritable-path native/SQL captures pass. PE sampling retains source QPC without invented native alignment; late/final reports outside admission remain legacy evidence. See [independent collector evidence](#independent-collectors-and-batch-transport). |
| R-HARN-TRACE-16.1–16.6 | Implemented: bounded producer pairs and whole-report slots, optional async spool worker, typed full-report batches, generation-safe shutdown and durable completion proof. Deferred remains default; native Perfetto export occurs after close in both modes. | Ownership/exhaustion/deadline fixtures, TLA+ and ThreadSanitizer pass; raw/native/SQL parity passes both modes. Matched live Wine/Metal overhead qualification remains open. The evidence evaluator requires supplied measurements; it does not acquire missing metrics. See [evidence](#independent-collectors-and-batch-transport). |
| R-HARN-TRACE-15.1–15.6 | Implemented: shared acquired reports, exact process counters/percentile populations, memory samples, qualified CPU/wait endpoints, generated PE report transport, queue/signpost and renderer artifact adapters. | Native/SQLite fixtures cover all families; see [shared diagnostic evidence](#shared-diagnostic-consumers). Live Wine overhead, external captures and capture-window coverage remain separately qualified. |
| R-HARN-TRACE-14.1–14.5 | Implemented: bounded atomic query-ledger/frame/append snapshot projections with source, population and aggregation metadata. | SDK-off 25/25 and SDK-on 28/28; pinned native/SQLite round trip covers 204 snapshot fields. See [evidence](#shared-query-and-counter-snapshots). Live Wine overhead remains unqualified; process fields outside CounterSnapshot are covered by R-HARN-TRACE-15. |
| R-HARN-TRACE-13.1–13.5 | Shared object-owned GPU endpoint sources, retained legacy stage attachments, common bounded CPU/wait records, native counter projections and SQL source keys. | SDK-off/on and actual Metal fixture evidence is recorded in [shared acquisition evidence](#shared-acquisition). Unbracketed historical legacy clocks remain unqualified for direct placement; R-HARN-TRACE-15 qualifies new endpoint brackets. Fresh Wine and observer-overhead qualification remain open. |
| R-HARN-TRACE-12.1–12.6 | Implemented: default overview, native queue/frame counter tracks, slice-to-SQL source links, supplemental CPU/wait/PE adapters and source-line log indexing, immutable SQLite, experiment and conformance provenance. | Native counter/SQLite round trip and deterministic failure fixtures pass. Full replacement of legacy producers and live migration overhead remain unqualified; PE QPC limits above still apply. |
| R-HARN-TRACE-1.1–1.3 | Catalogue profiles, unique attempts, frozen requests, build/source provenance, separate collector outcomes and atomic manifest sealing. | Python positive/negative fixtures pass; final catalogue Wine evidence is recorded in the matrix. |
| R-HARN-TRACE-2.1–2.3 | Process/thread/session incarnations, distinct raw/queue/CB identities and explicit cold-side relation resolution. | Native and Wine x64 GPU captures qualify typed submit-to-CB flows. Broad many-source/shared-CB fan-out remains unqualified; completion membership does not establish exclusive physical GPU contribution. |
| R-HARN-TRACE-3.1–3.4 | Declared clocks, bounded calibration validity, source metrics, unknown populations and legacy adapters. | Native and Wine x64 GPU calibration passes. Wine x86/x64 PE point brackets now pass the unchanged 1000 ns policy on three captures per architecture; unknown populations remain unknown. See [qualification](clocks/spec.md#qualification). |
| R-HARN-TRACE-4.1–4.3 | Cached gates, bounded POD buffers, generation-qualified admission and generated bounded PE transport. | Disabled ARM64 assembly, matched native emitter controls, and x86/x64 PE builds pass. ABI v2 independently calibrates both endpoints. Wine x86/x64 each pass three six-endpoint captures with zero loss and exact native consumer checks. |
| R-HARN-TRACE-5.1–5.3 | Immutable raw/derived artifact graph, native protobuf, pinned Trace Processor and fail-closed normalization. | Native and Wine x64 CPU/GPU captures pass pinned TP. New Wine x86/x64 PE point traces pass complete-attribution checks; historical failed traces remain rejected and zero loss alone is insufficient. |
| R-HARN-TRACE-6.1–6.4 | REA/module/address/ABI/installation validation and owned portable probe lifecycle. | No live target patching adapter is admitted. Static validity never claims activation, hits or state preservation. |
| R-HARN-TRACE-7.3 | Separate optional emulation profile with explicit capability rejection. | QEMU is not installed or qualified as a macOS/Wine performance equivalent. |
| R-HARN-TRACE-8.1–8.3 | Deterministic counterexamples, CPU/GPU lifecycle models, matched OFF/ON controls and frozen budgets. | No speedup or negligible-overhead claim. See exact run scope and limitations in the evidence matrix. |
| R-HARN-TRACE-9.1–9.3 | Private pinned opt-in unix SDK, SDK-free observer facade and deferred original-time native serialization. | Native SDK-off/on and x86_64 unix builds exercised; PE builds reject SDK linkage; public SDK symbols audited. |
| R-HARN-TRACE-9.4, 9.7 | Session generation/admission/drain/seal, atomic receipts, frozen limits and bounded failure cleanup. | Production lifecycle fixtures plus safety/progress and deliberate TLA counterexamples. |
| R-HARN-TRACE-9.5–9.6 | Import/replay/publication/encode/wait/query/submit/completion sites, opt-in detail and batched guest observations. | Final Wine x64 GPU captures resolve engine categories and one detail event; query applicability remains unobserved. Wine x86/x64 PE point traces now qualify original endpoint clocks, native/guest identities and native TP serialization; broad guest invocation attribution is not implied. |
| R-HARN-TRACE-9.8–9.9 | Native tracks/relations, loss checks and build/runtime test matrix. | SDK-off tests pass 17/17; SDK-on tests pass 20/20; x86/x64 PE and unix builds pass. Wine x64 CPU, CB+detail and encoder-stage captures pass exact consumer qualification; x86/x64 PE point captures now qualify at 247–810 ns and 476–956 ns respectively; see [repair evidence](clocks/spec.md#qualification). |
| R-HARN-TRACE-10.1–10.2 | Built-in Metal CB timestamps and optional render-stage counter samples with explicit capability/level outcomes. | Wine x64 CB+detail and encoder-stage traces qualify with requested levels attached; unsupported levels still fail explicitly. Completion callbacks remain retirement hints, not GPU timestamps. |
| R-HARN-TRACE-10.3–10.4 | Bounded generation-qualified slots, nonblocking admission, asynchronous polling, quarantine and safe retirement. | GPU model/code tests and intended mutant failures pass; native/Wine GPU captures retire with zero loss. Dedicated live timeout injection remains pending; no unbounded wait or production lifetime authority. |
| R-HARN-TRACE-10.5–10.7 | Source-specific API/tick metadata, actual device clock anchors and GPU track/CB bindings. | Apple M1 matched controls and Wine x64 stage/CB traces pass; GPU source metadata and calibration reach pinned TP. Historical PE captures remain failed cases; subsequent x86/x64 point-bracket runs qualify their own QPC mappings. |
| R-HARN-TRACE-11.1–11.3 | Platform-qualified manifests, loaded-site/ABI validation and thread/installation coverage accounting. | Live Linux perf/ptrace and macOS/Wine breakpoint adapters are unavailable and unqualified. |
| R-HARN-TRACE-11.4–11.6 | Portable wrap-safe perf parsing, loss/throttle records, sample/register semantics and attribution exclusions. | Fixtures do not establish live Linux scheduling or macOS target coverage. |
| R-HARN-TRACE-11.7–11.8 | Owned bounded attach/detach state model and fail-closed capability admission. | No live target mutation occurs without an admitted adapter. No perftrace code or mandatory dependency is included. |

## DirectWire production path qualification

R-HARN-TRACE-2, 3, 4, 9 and 10 now have production DirectWire callsites in
`device_c_direct_wire_ingress.cpp`, `dxmt9_direct_encode_queue.cpp`,
`dxmt9_command_queue.mm`, `dxmt9_direct_metal_encoder.mm` and the presenter.
The recorded chain is ingress/replay → queue publication → encode → submit →
completion observation. Typed `publishes`, `consumes`, `encoded_in`,
`submitted_in` and `observed_complete` edges use exact owner/work/CB identities;
membership does not assign exclusive GPU cost.

Wait scopes cover queue/slab capacity, upload capacity and consumption, worker
parking, ordinal drains, resource completion, frame latency, drawable acquisition,
pre-acquire joins, drawable tokens and offscreen output acquisition. PE upload
waits use the existing point-calibrated batch bridge. Their source QPC metadata
and guest identities survive the `wait` category.

`tracing_production_capture_gpu_spec.mm` publishes canonical shared-ring records,
calls the production doorbell and contiguous ingress, waits for actual Metal
completion and checks the expected BGRA clear pixel. Its Python driver requires
a connected flow chain and a paired production worker wait, then performs strict
normalization and pinned Trace Processor qualification for CPU-only,
command-buffer and encoder-stage captures. It does not inject synthetic engine
events. `tracing_session_spec.cpp` separately tests held GPU callback admission,
closure/rearm rejection and isolation from previous-generation callbacks.

Retained native Apple M1 evidence lives under
`experiments/output/tracing-production-wiring-20261213/`. The
`qualified-final-02/` capture qualifies all three levels. Encoder-stage captures
retain two paired intervals, a queried 24 MHz frequency, two-anchor calibration
and zero loss. Calibrated stage endpoints also agree with the independent Metal
commit-feedback host intervals. Earlier attempts retain the rejected calibration ranges, source
API annotation mismatch and quoted-CSV mismatch that the production test exposed.
The consumer now transfers annotation values as SQL hex to preserve embedded
quotes exactly.

SDK-on tracing/DirectWire regression passes 27/27; SDK-off passes 26 with the
SDK-only production capture skipped. Native and x86_64 unix builds pass, as do
both PE builds and install-name audits. The TLA inventory passes 82 safety,
4 progress and 210 expected counterexample configurations. Validation logs are
retained under `validation/`. `pe-wait-roundtrip-04/` additionally retains the
accepted PE upload-wait receiver fixture, qualified native trace and SQLite
integrity/field checks. Its catalogue check now compares the current complete
counter-key set rather than the historical count of retired counters.

This evidence covers the native provider and actual Metal 4 execution. It does
not qualify live Wine PE publication-to-ingress flows, every Present or upload
contention scenario, other GPU clock domains, or matched observer overhead.
PE x86/x64 compilation and batch fixtures cover transport compatibility; fresh
Wine and workload-specific contention captures remain separate evidence.

## Optional cross-run analytics

Optional [cross-run DuckDB/Parquet analysis](spec.md#optional-cross-run-analytics)
has a documented [directory layout](../../experiments/analysis/README.md)
and a developer CLI entry in `Brewfile`. No integrated exporter or scale/parity
benchmark is provided. Adoption is conditional on a measured analytical query need;
this is not a required runtime collector or a gap in per-run SQLite publication.

## Artifact retention

R-HARN-TRACE-18.1–18.7 is specified in [artifact retention](artifact-retention/spec.md).
Status: **partial**. `scripts/tracing/retain_trace_artifacts.py` implements
inventory, frozen explicit plans, manual digest-bound lifecycle reviews,
path/digest pins, conservative reverse-reference checks, a mutation lease,
quarantine/unlink journals, compact evidence preservation and availability
receipts. `scripts/tracing/retention_archive.py` supplies zstd archive publication,
bounded isolated extraction, exact file/tree verification and restore-to-new-path.
Archive/restore and evidence writes enforce the operation's free-space floor,
including simultaneous staging and allocation overhead. Focused tests are
`dxmt9-retention-archive` and `dxmt9-trace-retention`.

Eviction is limited to individual reviewed bulk files; directory bundles can be
archive-copied. Unknown/opaque dependency metadata blocks unqualified eviction. Automatic
producer lifecycle qualification, SQLite/DuckDB/Parquet dependency adapters,
other archive-aware analysis adapters, integrated 10 GiB analysis quotas and
unattended interrupted-operation recovery remain unimplemented. The mutation
lease does not lock producers; explicit offline owner closure is required.
Unqualified consumers require materialized source paths or explicit restoration. No automatic expiry or cleanup timer is enabled. See the
[operational workflow](../../experiments/analysis/retention.md).

R-HARN-TRACE-18.6–18.7: `retention_resolver.py` verifies frozen operation/content/archive
bindings, resolves under shared leases into bounded temporary storage, and rejects
interrupted, ambiguous or tombstoned histories. Pins,
owner/recovery checks, analysis-use documentation and age gates remain active.
Tests: `dxmt9-retention-resolver`, `dxmt9-retention-archive`,
`dxmt9-trace-retention`, and `dxmt9-audit-perf-docs-sources`. Native Perfetto/SQLite
readers and large directory-bundle eviction remain outside this admission scope.

## External Collection

External collection gaps are owned by the
[address/register probe contract](external-probes/spec.md):

| Contract | Status | Current evidence | Missing implementation or evidence |
|---|---|---|---|
| R-HARN-TRACE-11.1–11.3: platforms and sites | partial | REA provenance rules and the PE sampler provide discovery inputs; the Linux reference project is identified. | Admitted platform adapters, loaded-address/ABI validation, breakpoint capacity and thread-lifecycle coverage. |
| R-HARN-TRACE-11.4–11.6: transport and meaning | not started | Inspected perftrace blobs are reference material, not a qualified collector. | Wrap-safe/loss-aware transport, register/sample normalization, identity/clock joins, invocation checks and observer controls. |
| R-HARN-TRACE-11.7–11.8: lifecycle/admission | not started | [External probe verification](external-probes/spec.md#verification-and-admission) defines acceptance. | Attach/detach model/code evidence, actual Linux/macOS capability fixtures, preserved target state and pinned Perfetto consumer checks. |

## Existing Component Entry Points

R-HARN-TRACE-15 adds the remaining producer consumers. CPU endpoints use native
brackets and qualified wait pairs become slices; failed brackets stay explicit.
PE sampler/recorder reports use generated bounded transport, and process perf
fields/histogram outputs share acquired values. Queue/signpost and renderer
outputs have native/SQL adapters. These implementations do not establish that a
particular live trace window captured a collector's periodic or shutdown report.
External Instruments/Processor Trace/Xcode capture retain separate acquisition
and join only through qualified identity, clock and artifact provenance.

- `src/d3d9/d3d9_pe_thread_sampler.hpp`,
  `scripts/tracing/symbolicate_xctrace_pe.py`, and
  `scripts/perf/summarize_guest_pc_window.py` (`summarize`).
- `scripts/perf/summarize_xctrace_metal_intervals.py` and
  `tests/scripts/test_summarize_xctrace_metal_intervals.py`.

---

## Requirement Evidence Matrix

This matrix and the migration sections below cover the active requirements. Retired 7.1/7.2 remain reserved.
Implementation and qualification are separate: a deterministic fixture does not
qualify an actual platform collector or establish negligible observer cost.
Paths in the code column are repository-relative or unambiguous source basenames.
Test basenames live under `tests/scripts` or `tests/native/{backend,bridge}`;
formal models live under `specs/verification/tla`.

| Requirement | Contract | Code | Tests/model | Evidence and limits |
|---|---|---|---|---|
| R-HARN-TRACE-1.1 | Catalogue profiles, dry-run and bounded request | `scripts/run_apps/tracing_harness.py; scripts/run_apps/run_experiment.py` | `test_tracing_harness.py` | Profile fixtures/dry-run and live `conf-d3d9-triangle` x64 wrapper timeline runs pass; see the [CPU tracing](../../agents/skills/cputrace/SKILL.md) and [GPU tracing](../../agents/skills/gputrace/SKILL.md) and the captured attempt artifacts below. |
| R-HARN-TRACE-1.2 | Unique attempts and content provenance | `scripts/run_apps/tracing_harness.py: source_identity, attempt_paths` | `test_tracing_harness.py` | Hash-bound request and live wrapper artifact graph/manifest verified for the qualified 500 ms x64 timeline attempt. |
| R-HARN-TRACE-1.3 | Separate workload/collector outcomes | `scripts/run_apps/run_experiment.py; tracing_harness.py: verify_engine_receipt` | `test_tracing_harness.py` | Missing/failed required collector rejects; optional outcomes retained. |
| R-HARN-TRACE-2.1 | Incarnations and source records | `src/dxmt9/tracing/dxmt9_trace.cpp; dxmt9_trace_bindings.cpp; tracing_normalize.py` | `tracing_concurrency_spec.cpp; test_tracing_normalize.py` | Generation/admission fixtures pass; native CPU round-trip qualifies exact original timestamps and thread tracks. |
| R-HARN-TRACE-2.2 | Typed producer-consumer bindings | `device_c_direct_wire_ingress.cpp; dxmt9_command_queue.mm; tracing/perfetto_export.cpp` | `test_tracing_consumer.py` | Exact typed annotations and `submitted_in` endpoints pass on qualified native and Wine x64 command-buffer captures. |
| R-HARN-TRACE-2.3 | Raw/queue/CB identity separation | `dxmt9_trace.cpp; dxmt9_direct_metal_encoder.mm; dxmt9_device.mm` | `tracing_gpu_spec.cpp; test_tracing_normalize.py` | Metal 4 `MTL4CommitFeedback` GPU command-buffer tracing (`record_gpu_command_buffer_sample`) and `MTL4CounterHeap` encoder stage-boundary tracing (`record_gpu_stage_sample`) are both active via `attach_metal_device`. |
| R-HARN-TRACE-3.1 | Clock declarations and rational mapping | `scripts/tracing/tracing_normalize.py; dxmt9_trace_gpu.cpp; dxmt9_trace.cpp` | `test_tracing_normalize.py; tracing_gpu_spec.cpp` | Metal 4 `MTL4CommitFeedback` uses 1:1 `mach_absolute_time` host clock; Wine x86/x64 PE point brackets qualify at the unchanged 1000 ns policy; see [PE clock repair](clocks/spec.md#qualification). |
| R-HARN-TRACE-3.2 | Measurement-kind separation | `scripts/tracing/tracing_normalize.py` | `test_tracing_normalize.py` | Legacy wall/CPU/sample meanings preserved; no exclusive-cost inference. |
| R-HARN-TRACE-3.3 | GPU vs CPU completion semantics | `dxmt9_direct_metal_encoder.mm; dxmt9_trace.cpp` | `tracing_gpu_spec.cpp; tracing_runtime_spec.cpp` | Metal 4 commit-feedback GPU timestamps (`GPUStartTime`/`GPUEndTime`) emitted separately from CPU dequeue/completion. |
| R-HARN-TRACE-3.4 | Sample population and unknown coverage | `scripts/tracing/tracing_external.py; tracing_normalize.py` | `test_tracing_external.py; test_tracing_normalize.py` | Population/unknown retained; no scheduler or exclusive guest CPU claim. |
| R-HARN-TRACE-4.1 | Disabled hot-path gate | `dxmt9_trace.hpp; d3d9_pe_trace.hpp; production observation sites` | `tracing_runtime_spec.cpp` | Runtime-off fixtures pass; ARM64 false path has cached atomic load/branch without clock/payload call. |
| R-HARN-TRACE-4.2 | Bounded POD emission | `dxmt9_trace.cpp; tracing/session_state.hpp` | `tracing_concurrency_spec.cpp; TracingSessionLifecycle.tla` | Packed admission and bounded buffers pass; native emitter OFF/ON controls record 54 ns/event CPU delta in one bounded fixture, not a general overhead claim. |
| R-HARN-TRACE-4.3 | Bounded PE transport | `include/dxmt9/trace_batch.h; d3d9_pe_trace.cpp; device_c_trace.cpp` | `tracing_batch_spec.cpp` | ABI v2 and all four canonical builds pass. Three Wine captures per architecture each retain six independently calibrated PE endpoints, zero loss, and exact pinned TP agreement; bounded probe overhead is not a throughput qualification. |
| R-HARN-TRACE-5.1 | Raw/derived artifact graph | `tracing_harness.py; tracing_normalize.py; run_experiment.py` | `test_tracing_harness.py` | Input/artifact hashes, versioned envelopes, and live sealed manifests pass on the x64 Wine wrapper attempt. |
| R-HARN-TRACE-5.2 | Native protobuf and compatibility adapter | `tracing/perfetto_export.cpp; tracing_normalize.py; tracing_consumer.py` | `test_tracing_consumer.py` | Pinned native TP CPU round-trip and x64 Wine wrapper, command-buffer GPU, and stage GPU captures pass exact timeline/identity checks. |
| R-HARN-TRACE-5.3 | Fail-closed validity | `tracing_harness.py; tracing_normalize.py; tracing_consumer.py` | `test_tracing_harness.py; test_tracing_normalize.py` | Loss, pairing, identity, closure and clock negative fixtures pass. Historical uncovered/high-error PE captures stay rejected; new point-bracket captures qualify without changing the 1000 ns policy. |
| R-HARN-TRACE-6.1 | REA provenance validation | `scripts/tracing/tracing_external.py: validate_manifest` | `test_tracing_external.py` | Module digest/architecture/provider/address proof required; static hypotheses retained. |
| R-HARN-TRACE-6.2 | Loaded-site validation | `scripts/tracing/tracing_external.py: resolve_site, capability_preflight` | `test_tracing_external.py` | Hash/RVA/instruction validation; live code patching unsupported. |
| R-HARN-TRACE-6.3 | ABI and invocation exclusions | `scripts/tracing/tracing_external.py` | `test_tracing_external.py` | Unsupported ABI/state preservation claims rejected; no general injector admitted. |
| R-HARN-TRACE-6.4 | Actual activation/hit distinction | `scripts/tracing/tracing_external.py` | `test_tracing_external.py` | Static validation never establishes runtime hits; live target probes unavailable. |
| R-HARN-TRACE-7.3 | Separate emulated lane | `tracing_harness.py: TRACE_PROFILES; tracing_external.py` | `test_tracing_external.py` | QEMU optional, not launched or claimed equivalent to Wine/Metal. |
| R-HARN-TRACE-8.1 | Matched observer controls | `tools/tracing_gpu_smoke.mm; tracing_runtime_spec.cpp` | `tracing_gpu_smoke.mm` | Three matched 256-event native controls and three actual Metal OFF/ON pairs pass their declared fixture budgets and output hashes. |
| R-HARN-TRACE-8.2 | Performance claim limits | [Perfetto rules](../../agents/rules/trace_perfetto.rules.md); `tracing_harness.py` | `Acceptance artifacts below` | Three matched baseline/timeline pairs per x64 and x86 wrapper (12 runs) pass with identical `actual.bmp` hash; screenshot/catalogue-launch timing is not throughput and establishes no speedup or negligible-overhead claim. |
| R-HARN-TRACE-8.3 | Fixtures and model/code evidence | `tests/scripts/test_tracing_*.py; scripts/check/check_tracing_*.py` | `CPU/GPU TLA models and native specs` | CPU/GPU model safety/progress plus 11 deliberate tracing mutants pass; final runtime acceptance below. |
| R-HARN-TRACE-9.1 | In-process SDK producer | `dxmt9_trace.cpp; tracing/perfetto_export.cpp` | `tracing_runtime_spec.cpp` | Actual native producer export passed pinned consumer; concurrent independent SDK instance test passes. |
| R-HARN-TRACE-9.2 | Opt-in private SDK pin | `meson.options; src/dxmt9/meson.build; subprojects/perfetto/PINNED.md` | `Native/PE build matrix` | Default off; PE option rejected; license/digests retained. |
| R-HARN-TRACE-9.3 | Deferred original-time serialization | `dxmt9_trace.cpp; tracing/perfetto_export.cpp` | `tracing_runtime_spec.cpp; test_tracing_consumer.py` | SDK-free emitter and exact native TP round-trip pass original times/threads; explicit relation fixtures pass. |
| R-HARN-TRACE-9.4 | Generation/admission/drain/seal | `tracing/session_state.hpp; dxmt9_trace.cpp` | `TracingSessionLifecycle.tla; tracing_concurrency_spec.cpp` | Safety/progress and five deliberate mutants pass; production session tests cover delayed close, rearm, closed admission, loss and stale scopes. |
| R-HARN-TRACE-9.5 | Engine coverage and detail opt-in | `device_c_*.cpp; dxmt9_queue.mm; dxmt9_direct_metal_*.mm` | `Runtime/Wine acceptance` | Final x64 Wine captures resolve import/replay/queue/encode/wait/submit/completion; the CB+detail capture observes one detail event. Query applicability remains unobserved on these workloads. |
| R-HARN-TRACE-9.6 | Guest batch identity and clocks | `d3d9_pe_trace.cpp; device_c_trace.cpp` | `tracing_batch_spec.cpp` | Three captures per architecture qualify all 18 PE endpoints: x64 247–810 ns, x86 476–956 ns. Original QPC/API, same-session native/guest identities, first/last endpoint bounds and native TP annotations agree. See [PE clock repair](clocks/spec.md#qualification). |
| R-HARN-TRACE-9.7 | Frozen request and receipt | `tracing/config.cpp; dxmt9_trace.cpp; tracing_harness.py` | `tracing_config_spec.cpp; test_tracing_harness.py` | Digest/type/path/category checks and actual atomic receipt pass; timeout/failure fixtures retain incomplete outcomes. |
| R-HARN-TRACE-9.8 | Tracks/relations/loss/precision | `tracing/perfetto_export.cpp; tracing_consumer.py` | `test_tracing_consumer.py` | Pinned TP checks exact endpoint annotations, tracks and zero-loss qualification on active native and x64 Wine wrapper captures. |
| R-HARN-TRACE-9.9 | Build/runtime matrix | `meson.build; src/dxmt9/meson.build` | `Canonical builds; tracing_runtime_spec.cpp` | PE x86/x64 and unix builds pass; SDK-off tests pass 17/17 and SDK-on tests pass 20/20. Wine x64 CPU, command-buffer+detail, and encoder-stage traces qualify. The PE repair adds qualified x86/x64 endpoint captures and SDK-on 19/19, SDK-off 18/18 focused checks including the install-name audit. |
| R-HARN-TRACE-10.1 | Independent Metal collector | `dxmt9_trace_gpu.hpp/.cpp; dxmt9_trace.cpp; dxmt9_direct_metal_encoder.mm` | `tracing_gpu_spec.cpp` | Diagnostic-owned Metal 4 commit-feedback samples; production lifetime authority unchanged. |
| R-HARN-TRACE-10.2 | Actual capability and level selection | `dxmt9_trace.cpp; tracing/config.cpp` | `tracing_gpu_spec.cpp` | Command-buffer level (`MTL4CommitFeedback`) and encoder-stage level (`MTL4CounterHeap`) are both active; `DrawBoundary` remains unsupported. |
| R-HARN-TRACE-10.3 | Generation-qualified retirement | `tracing/gpu_retirement_state.hpp; dxmt9_trace_gpu.cpp` | `TracingGpuRetirement.tla; tracing_gpu_retirement_spec.cpp` | 936 predicate tuples; safety/progress and six intended counterexamples pass. |
| R-HARN-TRACE-10.4 | Asynchronous bounded collection | `dxmt9_trace.cpp; dxmt9_direct_metal_encoder.mm` | `tracing_gpu_spec.cpp; check_tracing_gpu_retirement.py` | Metal 4 commit-feedback completion emits bounded POD GPU pairs with lock-free inactive fast path; live timeout injection remains pending. |
| R-HARN-TRACE-10.5 | Source-specific GPU evidence | `dxmt9_trace.cpp; dxmt9_trace_gpu.cpp; tracing_normalize.py` | `tracing_gpu_spec.cpp; test_tracing_normalize.py` | Metal 4 command-buffer (`MTL4CommitFeedback`) and encoder-stage (`MTL4CounterHeap`) source timestamps plus 1:1 `mach_absolute_time` calibration metadata emitted and qualified on Apple M1. |
| R-HARN-TRACE-10.6 | GPU tracks and CB relations | `tracing/perfetto_export.cpp; tracing_consumer.py; dxmt9_direct_metal_encoder.mm` | `test_tracing_consumer.py` | `assign_gpu_tracks` and `perfetto_export.cpp` map `MTL4CommandBuffer` pairs onto GPU tracks with work/queue correlation. |
| R-HARN-TRACE-10.7 | Device and matched controls | `tools/tracing_gpu_smoke.mm` | `GPU TLA/native fixtures; native Metal smoke` | Apple M1: three matched 64x64 triangle/clear pairs, identical full-surface hash 0746f2c4157f2383, actual stage/CB timestamps, zero loss. |
| R-HARN-TRACE-11.1 | Platform-qualified external lanes | `scripts/tracing/tracing_external.py` | `test_tracing_external.py` | Explicit capabilities; Linux/macOS live adapters unqualified/unavailable. |
| R-HARN-TRACE-11.2 | Address/register/ABI manifest | `scripts/tracing/tracing_external.py` | `test_tracing_external.py` | Loaded-generation/address/register masks remain distinct from named arguments. |
| R-HARN-TRACE-11.3 | Thread and installation coverage | `scripts/tracing/tracing_external.py` | `test_tracing_external.py` | Policies and coverage validated; no live all-thread completeness claim. |
| R-HARN-TRACE-11.4 | Perf ring transport | `scripts/tracing/tracing_external.py: perf record parsing` | `test_tracing_external.py` | Portable wrap/size/loss/throttle fixtures; Linux execution not available. |
| R-HARN-TRACE-11.5 | Observation kinds and source identity | `scripts/tracing/tracing_external.py; tracing_normalize.py` | `test_tracing_external.py` | Samples/hits/stops/scopes kept distinct; addresses never imply object identity. |
| R-HARN-TRACE-11.6 | External observer limits | `scripts/tracing/tracing_external.py` | `test_tracing_external.py` | No exact duration from unmatched hit pairs; live observer controls unqualified. |
| R-HARN-TRACE-11.7 | Owned bounded lifecycle | `scripts/tracing/tracing_external.py: ProbeSession` | `test_tracing_external.py` | Portable owned detach/failure protocol fixtures; no target mutation adapter admitted. |
| R-HARN-TRACE-11.8 | Platform adapter admission | `scripts/tracing/tracing_external.py: capability_preflight` | `test_tracing_external.py` | Fail-closed unavailable status; no perftrace dependency or unlicensed copied code. |

### Acceptance artifacts

Raw local validation artifacts are kept under ignored
`experiments/output/tracing-acceptance/`. The current qualified captures are:

| Lane | Artifact directory | Result |
|---|---|---|
| Native CPU / SDK round-trip | `experiments/output/tracing-acceptance/dxmt9-tracing-runtime-77042/` | 50 engine events; closed window; zero loss; normalized bundle and pinned TP receipt qualify. |
| Native Metal command buffer | `experiments/output/tracing-acceptance/integrated-metal-smoke-270/` | 8 total events, including 4 GPU events; zero loss; 2 `submitted_in` flows; normalized bundle and pinned TP receipt qualify. |
| Native Metal encoder stage | `experiments/output/tracing-acceptance/integrated-metal-stage-smoke-270/` | 6 total events, including 4 GPU events; zero loss; 1 `submitted_in` flow; two-anchor calibration and pinned TP receipt qualify. |
| Wine x64 CPU timeline | `experiments/output/conf-d3d9-triangle-tracing-window-x64-trace-df36a79cffdd404da85d30de1f06b912/` | `wine_triangle.cpp` wrapper; 500 ms closed window; workload and trace qualification pass with pinned TP. |
| Wine x64 encoder-stage | `experiments/output/conf-d3d9-triangle-tracing-stage-final-x64-trace-d962bb867fed4406849ff7a68068e186/` | 43 total events, including 6 GPU events; zero loss; GPU stage request attached; four complete TP flows; strict trace qualification passes. |
| Wine x64 command-buffer + detail | `experiments/output/conf-d3d9-triangle-tracing-cb-detail-final-x64-trace-dadab305ece94d46b89c4300c3271c64/` | 42 total events, including 4 GPU events; zero loss; one detail event; four complete TP flows; strict trace qualification passes. |
| Wine x86/x64 PE observations | `experiments/output/conf-d3d9-triangle-tracing-pe-final-x86-trace-d31398a450a7432488b2338f84366106/` and `experiments/output/conf-d3d9-triangle-tracing-pe-final-x64-trace-a03b2809d50f463da078aef884831403/` | Each has 45 total events including 8 PE events; zero loss and complete engine receipt. Trace qualification correctly fails: QPC mapping/calibration is uncovered or missing and uncertainty exceeds the frozen 1000 ns policy. |
| SDK configuration builds and tests | `experiments/output/tracing-acceptance/{sdk-off-final-build.log,native-sdk-off-settled-tests.log,sdk-on-final-build.log,final-20-tests.log,pe32-final-build.log,pe64-final-build.log,unix-sdk-off-final-build.log,unix-sdk-on-restored-build.log}` | SDK-off tests 17/17; SDK-on tests 20/20; x86/x64 PE and unix builds complete. |
| Matched Wine wrapper controls | `experiments/output/tracing-acceptance/matched-wine-evidence.json` and `matched-wine-results.json` | Three baseline/timeline pairs each for x64 and x86; all 12 runs pass with identical `actual.bmp` hash `e1a0b87d3e0ad47602a8dbc2983e5105aeeb9ccca3501ad1974c678545b97567`. |

The x86 Wine PE capture is deliberately retained as a failed strict-qualification
case, as is the corresponding x64 PE capture: observed event presence and zero
loss do not substitute for a calibrated QPC mapping. Qualified x64 CB/stage
traces establish those GPU collector lanes for this runtime/workload pair only.
The matched wrapper runs use screenshot and catalogue-launch timing, not
throughput measurements. Live Linux and macOS external probe adapters remain
unavailable. Portable parser tests do not qualify those platform executions.

The finalized artifact inventory contains 418 files and has SHA-256
`fced3c997afc279c40efb2abb708388765c1ec9eb0745c475bce662e15a7b851` in
`experiments/output/tracing-acceptance/artifact-inventory.json`.


### PE endpoint clock repair

The follow-up [point-bracket protocol and qualification](clocks/spec.md) replace
previous-batch clock reuse. Raw historical failures above remain unchanged.
New evidence lives under `experiments/output/tracing-pe-clock-fix/`, including
`wine-evidence.json`, `matched-results.json`, `abi-lockstep.json`, SDK-on/off
build and test logs, and the native point serialization round-trip. Three
baseline/timeline pairs per architecture (12 runs) pass with the same image
hash recorded above. All six PE captures pass strict normalization and pinned
Trace Processor; each retains six endpoints and zero loss. This is clock,
identity, serialization and output qualification for the fixture, not a
negligible-overhead or general guest-function attribution claim.

### Perfetto-first observation migration

R-HARN-TRACE-12.1–12.6, R-HARN-8.1 and R-TEST-12.22 are implemented by
`tracing_store.py`, `tracing_harness.py`, `run_experiment.py`,
`run_d3d9_conformance.py` and the native metric exporter. The default `overview`
requests optional command-buffer timing; strict GPU detail remains explicit.
SQLite stores normalized observations, source-line diagnostic fields, test
verdicts, exact values, source clocks, artifact bindings and provenance.

Deterministic evidence: `test_tracing_store.py`, `test_tracing_harness.py`,
`test_run_d3d9_conformance.py`, `test_tracing_consumer.py` and
`tracing_runtime_spec.cpp`. Cases include unknown clocks, clipped scopes, large
unsigned values, hashed capture directories, malformed/missing supplemental
inputs, collisions/symlinks, digest mismatch, unknown event links, original
workload/test failures and native integer-counter CSV decoding.

Local validation artifacts live under
`experiments/output/perfetto-unification/validation/`. The retained
`dxmt9-tracing-runtime-13110` capture under the same parent contains 54 native
records, four counter samples and three typed flows. Its `consumer.json` passes
pinned Trace Processor v58.2 exact expectations; its companion SQLite retains
all source records. SDK-off tracing tests pass 18/18; the SDK-on tracing/legacy/conformance set
passes 22/22; TLA verification passes.
These are native/fixture and dry-run checks, not fresh Wine workload or observer
cost qualification. Complete replacement of legacy producers and guest attribution beyond the
qualified PE point-bracket fixture remain open as recorded in gap.md. Shared
GPU acquisition was subsequently implemented and verified below.

### Shared acquisition

R-HARN-TRACE-13.1–13.5 are implemented by
`src/dxmt9/observations/` (plus `gpu_source` observation wiring),
`StageSampleBuffer::reserve/resolve`, the render-pass attachment selection,
queue diagnostics, native counter exporter, normalizer and pinned consumer.
The [shared acquisition spec](collection/spec.md#shared-observation-acquisition) owns the lifetime and
measurement semantics.

| Contract | Code/test evidence | Limits |
|---|---|---|
| 13.1: one physical acquisition | Counting-source concurrency checks require exactly one shared endpoint/pair read; actual Metal render-pass timestamps agree between legacy and trace consumers. | Shared capture may cost more CPU than legacy bulk resolve; no overhead reduction claim. |
| 13.2: independent ownership | `shared_observation_spec.mm` checks close-before-completion, explicit retained-object destruction, wrong device/ticket generation, failed/missing timestamps, bounds rejection and fresh object lifetimes. | Existing `TracingGpuRetirement`/`TracingSessionLifecycle` safety and progress abstractions remain unchanged; Metal ownership and source caching are additionally tested in C++. |
| 13.3: CPU/wait semantics | `BoundedRecords`, existing CPU/wait fixtures and `test_shared_observation_capture.py` compare each native counter to the original CSV value. | Detailed gates/windows remain explicit; wait projections are result-time counters, not aligned wait slices. |
| 13.4: provenance | Raw/receipt acquisition contract, source keys, per-consumer counts, empty-source metadata and companion SQL round trip; pinned TP compares all 16 source/version/timestamp-kind counter annotations. | Join keys do not qualify unknown process incarnations or legacy clocks; legacy files remain acquisition evidence. |
| 13.5: matrix | SDK-off tracing/legacy/shared set 21/21; SDK-on 23/23; full TLC inventory passes (71 safety, 8 progress, 178 intended counterexamples). The final shared bounds/ownership test also passes SDK-off. | No fresh Wine workload, Rosetta overhead comparison or live timeout injection was performed for this migration. |

Retained evidence is under `experiments/output/shared-observation-samplers/`:
`validation/` contains SDK-off/on, bounded-source and TLC logs.
`dxmt9-tracing-runtime-64302/` contains 60 native events, 8 native counter samples,
3 flows, zero loss, a qualified pinned v58.2 `consumer.json`, legacy CPU/wait
files, and `observations.sqlite`. SQL integrity/foreign keys pass; ten SQL
counter rows include the two additional legacy CPU projections. SQL SHA-256:
`bfa70b4fb60e00aa4b5f20bcfc8526723bedd64b1c08394a4aef5f77662585f5`.
The earlier `dxmt9-tracing-runtime-60097` diagnostic capture retains the consumer
mismatch that exposed equal-timestamp counter ordering and missing native counter
annotations; it is not qualified evidence. Both defects have regression tests.

### Shared query and counter snapshots

R-HARN-TRACE-14.1–14.5 are implemented by
`observations/{metadata.hpp,snapshot_sink.hpp,perf_fields.inc}`, `perf/dxmt9_perf_snapshot.hpp`,
query backend/receipt ledger projections, `append_diag::snapshot`, frame reports,
and the native exporter/consumer. The [snapshot contract](collection/spec.md#shared-query-and-counter-snapshots)
defines source populations, report cadence and aggregation semantics.

| Contract | Evidence | Limits |
|---|---|---|
| 14.1: acquired query totals | `shared_snapshot_spec.cpp` compares valid/invalid/counts-only populations, elapsed sums/maxima and first/4096/final report cadence; existing backend/receipt specs preserve results and nested observation. | Coarse cumulative reports do not recover individual poll intervals; short late captures can miss the next report. |
| 14.2: frame/append snapshots | Complete 71-field frame catalogue plus regression census; deterministic 10−3 draw delta, 2−4 clamping, UINT64_MAX latest PSO ID, and actual nested append scopes. | Frame subset excludes broader process histograms/counters; unenabled detail fields are not measured zero. |
| 14.3: provenance | `test_shared_snapshot_capture.py` checks 204 fields across five snapshots, pinned TP value/annotation parity, exact unsigned identity, SQLite integrity/foreign keys and test-result provenance. | Snapshot time is observation time; source ordinal is not a legacy log line or a clock mapping. |
| 14.4: independent consumers | One bounded batch uses the existing generation-qualified writer lease. Counting-sink and actual session tests reject stale generations, numeric overflow and insufficient capacity without partial native rows. SDK-off leaves legacy collection available. | Existing TracingSessionLifecycle model applies; no production query sequencing or resource retirement changes. |
| 14.5: matrix | SDK-off focused set 25/25; SDK-on 28/28. Full TLC passes 71 safety, 8 progress and 178 intended counterexamples. Existing CPU/wait source round trip also passes. | Native/fixture evidence only; no fresh Wine workload or matched observer-overhead claim. |

Retained artifacts live under `experiments/output/shared-diagnostic-snapshots/`.
`validation/` contains sanitized SDK-off/on results, build logs and TLC output.
`qualified/dxmt9-tracing-runtime-17448/` contains the native trace, normalized
bundle, qualified pinned v58.2 receipt and companion SQLite. Native TP reports
52 complete slices, 208 counter rows, three flows and 2016 exact observation
counter annotations, with no open slices or incomplete flows. The capture has
zero loss. SQLite SHA-256:
`b3eb5ab840c4da176c24454f23595ec86a46779c1df13bd3bff9bff6ca0a3408`.

The retained `diagnostic2/` receipt records the initial equal-timestamp instant
depth mismatch. Pinned TP nests simultaneous zero-duration instant rows for
layout; the consumer now reproduces that rule without shifting timestamps or
inventing measured durations. A focused regression and the real native round
trip cover the correction. These rows do not establish nested workload phases.


### Shared diagnostic consumers

R-HARN-TRACE-15.1–15.6 extends the previous query/frame/append increment to all
remaining producer families. It shares acquired diagnostic report bytes, exact
counter/percentile observations and existing artifact serialization; it does not
infer acquisition from parsing an unrelated log after execution.

| Family | Implementation | Verification |
|---|---|---|
| Query timeline/split/core/drain/poll | `util/log/log.cpp` fans out the existing bounded report through the SDK-free consumer; source tags/populations survive. | Production drain ledger and query report through native/SQL fixture; existing query observer specs. |
| Process counters and histograms | `dxmt9_perf_counters_report.cpp` reuses each table load/percentile observation and exact disposition/outcome values; percentile sample census comes from the same sorted ring. | Counting fixture tests all 2416 table entries, exact unsigned values and legacy formatting; native fixture executes the full production report. |
| Process memory | `sampleProcessMemory` projects the existing OS sample and failures. | Native fixture performs one actual sample; SQL verifies sample status and exact fields. |
| CPU supply/wait | `observations/endpoint.hpp` brackets the existing clock read; full detail rows remain linked by ordinal. Qualified wait pairs become native slices; failed brackets remain explicit. | Original row tests, invalid/reversed/wide endpoint tests, deterministic interval round trip and actual CPU collector. |
| PE sampler/recorder | `D9CDiagnosticReport` and generated bridge operation preserve report bytes, guest incarnation and generation; receipt time is explicit. | x86/x64 builds, native production receiver, malformed/stale records, loss handling and ABI field fingerprint regression. SuspendThread sampling itself is unchanged and remains diagnostic-only. |
| Queue/signposts | Existing queue text snapshot fans out; commit/draw/frame signpost sites retain IDs in native records. | Production queue and signpost adapters in runtime fixture; draw detail remains opt-in. |
| Renderer | `diagnostic_file.hpp` links already serialized DAG/draw/encoder/resource artifacts; native logs use the shared report path. | JSON/CSV structural import, hash/event links, large identities and artifact failure/provenance tests. No GPU re-capture. |

Common bounded report tests cover atomic fragment admission, stale/disabled
consumers, truncation, exact bytes across UTF-8 boundaries and concurrent
non-overlapping reservations. The shared reservation uses the existing writer
lease, generation and drain/seal protocol. Whole process counter reports remain
relaxed multi-field observations; they are not atomic renderer snapshots.

Final SDK-off regression passed 29/29 plus the install-name audit; final SDK-on
regression passed 34/34. Both PE architectures and the x86_64 unix provider
build with ABI hash `0x2afc5cb7fa384bf2`.
The pinned v58.2 consumer and immutable SQL capture is retained under
`experiments/output/remaining-diagnostic-consumers/qualified-final/` with 95 complete
slices, 2927 counters, 3 flows, 31925 exact counter annotations and 2755 shared
reports. Test provenance and source hashes survive SQLite publication. Sixteen
additional sequential/concurrent captures qualified. An initial concurrent
snapshot round trip reported TP diagnostics; subsequent repeated captures and
the complete matrix passed, without weakening qualification policy. The first
SDK-off install-name audit overlapped an unfinished x86_64 build; it passed once
that full build and its fixup completed. A CPU-supply timing fixture under
parallel builds observed 20.65 ms CPU / 42.05 ms wall and failed its >0.5 ratio
control; the subsequent complete SDK-off matrix passed without changing the
control. These environmental failures remain in the ignored validation logs.

TLC passed 71 safety models, 8 progress configurations and 178 intended
counterexamples. Python tracing tests passed 78/78; structural/report tests and
ABI fingerprint tests provide additional focused coverage. Native fixtures and
cross-builds are not fresh live Wine workload or observer-overhead evidence.
The larger bounded record and diagnostic capacity partition require matched
controls before performance-transfer claims. External Instruments/Processor
Trace/Xcode capture qualification remains independent.

### Independent collectors and batch transport

R-HARN-TRACE-16/17 implementation is recorded by
[collector independence](collection/spec.md#independent-collectors-and-shared-observation-records) and
[asynchronous drain](collection/spec.md#bounded-trace-producers-and-asynchronous-drain). The implementation separates
acquisition from legacy delivery and uses the original collector gates.

| Contract | Code and executable evidence |
|---|---|
| Raw PE samples and final populations | `d3d9_pe_thread_sampler.hpp`, `d3d9_pe_trace.cpp`, `device_c_trace.cpp`, diagnostic ABI v2; sampler field tests, native production receiver rejection tests, x86/x64 compilation and generated ABI fingerprint tests. |
| One acquired full perf report | `observations/value_batch.hpp`, `dxmt9_perf_counters_report.cpp`; exact unsigned values, copied keys, source mutation, whole-batch overflow and contention tests. |
| Semantic/structural consumers | `util/log/log.cpp`, bounded `StructuredOutputFile`; log filtering independence, exact dual parity, failed file output and direct SQL report linkage. |
| Bounded ownership and completion | `tracing/batch_transport.hpp`, `tracing/session_state.hpp`, `dxmt9_trace.cpp`; partial publication, blocked/failed persistence, exhaustion, stale generation, stop/rearm and deadline decision fixtures. `TracingBatchTransport` adds three deliberate publication/recycle/reuse mutants. |
| Qualified native and SQL output | `tracing_consumer.py`, `tracing_store.py`, `tracing_harness.py`; named binary fields, exact payloads, QPC qualification, direct structure rows, frozen transport, spool digests and candidate/completion-proof binding. |
| Workload overhead acceptance | `qualify_trace_observer.py` requires three matched repetitions per mode and numeric budgets frozen before collection. Positive/negative input fixtures pass; fresh workload measurements are not supplied by this evaluator. |

Validation artifacts are retained under ignored
`experiments/output/independent-trace-collectors/`. SDK-on regression passes
35/35 and SDK-off passes 31/31. Python tracing contracts pass 81/81,
shared-store tests 30/30, observer-evidence tests 3/3 and bridge ABI tests 9/9.
Both PE architectures and the x86_64 unix provider build with generated ABI hash
`0xd335edebfeb41c3e`; the install-name audit passes. ThreadSanitizer transport
and writer-admission fixtures pass. TLC completes 72 safety models, 8 progress
configurations and 181 intended counterexamples.

Native capture checks cover deferred/async with dual, trace-only and failed
legacy paths, plus separate legacy-only acquisition checks. Each qualified
capture retains native protobuf, raw JSONL, candidate receipt, terminal proof,
Trace Processor receipt and immutable SQLite; async also retains the spool.
The round-trip fixture uses 512-event producer blocks to accommodate its
contiguous snapshot burst. The default 64-event policy and explicit pool
exhaustion remain covered by transport fixtures; larger capacity is not an
overhead improvement claim.

The final eight lanes are retained under `sealed-{deferred,async}-*`, with
`validation-summary.json` indexing outcomes and validation log hashes. Each of
the six native/SQL lanes contains 2756 complete shared reports. The two
legacy-only lanes verify acquisition selection without asserting absent native
CPU/wait detail. A separate final read-only review found no remaining ownership,
generation, completion-proof or SDK flush/loss-ordering blocker.

Initial validation exposed SDK packet loss during a burst of thousands of
counter records. The pinned consumer rejected the missing counters even though
pre-read SDK statistics had reported no loss. Cold export now flushes every
64 records within the remaining deadline and checks statistics after `ReadTrace`,
when the SDK discovers dropped fragments. Failed artifacts and their diagnostics
remain in the local evidence directory; no checks or loss records were removed.

These are native fixtures and cross-build evidence, not fresh live Wine/Metal
sampling or overhead qualification. PE raw QPC brackets have no native mapping;
resume failure stops further output and retains legacy failure counters. A final
population/report outside trace admission remains legacy evidence. Async mode
persists a bounded raw spool during collection and exports the canonical native
timeline after close; it does not provide online Perfetto streaming. SDK service
and cold export costs remain part of observer qualification.
