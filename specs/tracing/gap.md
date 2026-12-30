---
type: "Spec Gap"
title: "Detailed Performance Tracing Gaps"
description: "Existing observation primitives and missing integrated trace qualification."
tags: [specs, tracing, gap]
---

# Detailed Performance Tracing Gaps

Active implementation and qualification gaps for [requirements](requirements.md) and [spec](spec.md). Implementation/fixtures and live Wine/external collector qualification remain separate; native smoke does not establish negligible overhead.

## Active Qualification & Feature Gaps

| Area | Status | Missing work / qualification limit | Requirements |
|---|---|---|---|
| Live Wine PE-to-DirectWire & contention overhead | partial | Native Metal DirectWire + PE batch fixtures qualify, but live Wine PE publication-to-ingress flows, Present/upload contention scenarios, non-M1 clock domains, and matched 3-rep OFF/ON overhead budgets (`qualify_trace_observer.py`) remain unqualified. | `R-HARN-TRACE-2`, `3`, `8.1`–`8.2`, `9.5`–`9.9`, `13`–`17` |
| Producer migration & live query coverage | partial | `[dxmt9-perf]`/`frame`/`work`, query/upload/allocator diagnostics, DirectWire, queue/CB/stage, and PE `producer_frame`/sampler feed shared `observations::`; live query-drain and overhead qualification remain open. | `R-HARN-TRACE-9.5`, `12.1`–`12.6`, `15` |
| Fan-out causality & exclusive GPU cost | partial | Typed submit-to-CB edges pass on native and x64 Wine captures; broad many-source/shared-CB fan-out remains unqualified and completion membership does not establish exclusive physical GPU cost. | `R-HARN-TRACE-2.2`, `3.3` |
| GPU draw-boundary level & timeout injection | partial | `MTL4CommitFeedback` CB and `MTL4CounterHeap` stage tracing are active on Apple M1; `DrawBoundary` remains unsupported and live timeout-injection fault testing remains pending. | `R-HARN-TRACE-10.2`, `10.4` |
| Triggered capture, `xctrace` sidecar & built-in MCP | partial | Engine trigger evaluator, `AF_UNIX` control socket, HUD `com.dxmt9.trace`, `tracing_sidecar.py`, `trace_ctl.py`, `trace_mcp_server.py`, `run_experiment.py` hooks, `F-TRACE-2.1` (Lean trigger policy & codegen), and `F-TRACE-2.2` (`TracingTriggerSidecar.tla`) exist; live macOS Wine integration remains pending ([triggers spec](triggers/spec.md)). | `R-HARN-TRACE-20.1`–`20.9`, `F-TRACE-2`, `F-TRACE-2.1`, `F-TRACE-2.2` |
| Cross-run DuckDB/Parquet analytics | optional | Directory layout (`experiments/analysis/README.md`) and Brew CLI exist; no integrated exporter or scale/parity benchmark exists (not a gap in per-run SQLite). | `spec.md` |

## Artifact retention

Partial (`R-HARN-TRACE-18.1`–`18.7`, see [artifact retention spec](artifact-retention/spec.md) and [retention workflow](../../experiments/analysis/retention.md)): `retain_trace_artifacts.py`, `retention_archive.py`, and `retention_resolver.py` implement inventory, frozen plans, manual digest-bound reviews, conservative reverse-ref checks, mutation leases, zstd archive/restore, and bounded temp resolution.

Open gaps: directory-bundle eviction beyond single files, automatic producer lifecycle qualification, SQLite/DuckDB/Parquet and native Perfetto dependency adapters, integrated 10 GiB analysis quotas, unattended interrupted-operation recovery, and automatic expiry/cleanup scheduling.

## External collection

Owned by [external probe spec](external-probes/spec.md):

| Contract | Status | Current state | Missing implementation or evidence |
|---|---|---|---|
| `R-HARN-TRACE-11.1`–`11.3`: platforms & sites | partial | REA provenance rules and PE sampler provide discovery inputs. | Admitted Linux/macOS adapters, loaded-address/ABI validation, breakpoint capacity, and thread-lifecycle coverage. |
| `R-HARN-TRACE-11.4`–`11.6`: transport & meaning | not started | Portable perf-ring parsing fixtures only. | Live wrap-safe/loss-aware transport, register/sample normalization, identity/clock joins, invocation checks, and observer controls. |
| `R-HARN-TRACE-11.7`–`11.8`: lifecycle & admission | not started | Acceptance contract defined in `external-probes/spec.md`. | Attach/detach model/code evidence, live capability fixtures, target-state preservation, and pinned Perfetto consumer checks. |

## Requirement Evidence Matrix

Maps active `R-HARN-TRACE-*` groups (retired `7.1`/`7.2` reserved) to code, tests/models, and remaining limits. Test basenames live under `tests/scripts/` or `tests/native/{backend,bridge}/`; formal models under `formal/tla/`.

| Requirements | Contract scope | Primary code & tests/models | Evidence status & remaining limits |
|---|---|---|---|
| `R-HARN-TRACE-1.1`–`1.3` | Catalogue profiles, attempt provenance, separate outcomes | `tracing_harness.py`, `run_experiment.py`; `test_tracing_harness.py` | Profile fixtures & sealed x64 wrapper manifest pass; multi-title catalogue breadth remains open. |
| `R-HARN-TRACE-2.1`–`2.3` | Incarnations, typed producer-consumer relations, raw/queue/CB identity | `dxmt9_trace.cpp`, `dxmt9_command_queue.mm`, `dxmt9_direct_metal_encoder.mm`; `tracing_gpu_spec.cpp`, `test_tracing_consumer.py` | Native & x64 Wine CB/stage captures qualify; broad shared-CB fan-out remains unqualified. |
| `R-HARN-TRACE-3.1`–`3.4` | Rational clocks, measurement-kind & CPU/GPU completion separation, unknown populations | `tracing_normalize.py`, `dxmt9_trace_gpu.cpp`; `test_tracing_normalize.py`, `tracing_gpu_spec.cpp` | `mach_absolute_time` GPU + Wine x86/x64 PE point-bracket clocks (`1000 ns` policy, [clocks spec](clocks/spec.md#qualification)) pass; unknown populations stay explicit. |
| `R-HARN-TRACE-4.1`–`4.3` | Disabled fast-path gate, bounded POD admission, bounded PE batch transport | `dxmt9_trace.{hpp,cpp}`, `d3d9_pe_trace.cpp`, `device_c_trace.cpp`; `tracing_{runtime,concurrency,batch}_spec.cpp`, `TracingSessionLifecycle.tla` | ARM64 off-gate, ABI v2 PE x86/x64 6-endpoint zero-loss captures pass; general Wine throughput overhead unqualified. |
| `R-HARN-TRACE-5.1`–`5.3` | Raw/derived artifact graph, protobuf/SQLite export, fail-closed checks | `tracing_harness.py`, `tracing_normalize.py`, `tracing_consumer.py`, `perfetto_export.cpp`; `test_tracing_{harness,normalize,consumer}.py` | Pinned Trace Processor v58.2 CPU/GPU/PE checks pass; unbracketed historical captures remain rejected. |
| `R-HARN-TRACE-6.1`–`6.4` | REA manifest/loaded-site validation, ABI/activation exclusions | `tracing_external.py`; `test_tracing_external.py` | Static validation passes; live target probes & patching remain unsupported. |
| `R-HARN-TRACE-7.3` | Optional separate emulated lane | `tracing_harness.py`, `tracing_external.py`; `test_tracing_external.py` | QEMU profile rejected unless explicitly installed; never claimed equivalent to Wine/Metal. |
| `R-HARN-TRACE-8.1`–`8.3` | Matched OFF/ON controls, performance claim limits, TLA+ & mutant gates | `tools/tracing_gpu_smoke.mm`, `qualify_trace_observer.py`; TLA+ models & `tracing_runtime_spec.cpp` | Native/Metal smoke pairs pass; live Wine/Metal workload throughput & observer-overhead budgets remain unqualified. |
| `R-HARN-TRACE-9.1`–`9.9` | Private opt-in SDK, deferred original-time serialization, DirectWire/PE matrix | `dxmt9_trace.cpp`, `tracing/session_state.hpp`, `tracing/config.cpp`, `perfetto_export.cpp`; `tracing_{config,concurrency,batch,session}_spec.cpp` | SDK-off/on + x86/x64 PE + unix builds pass; live Wine PE-to-DirectWire & query-drain coverage remain open. |
| `R-HARN-TRACE-10.1`–`10.7` | Independent Metal GPU collectors, generation retirement, CB/stage calibration | `dxmt9_trace_gpu.{hpp,cpp}`, `tracing/gpu_retirement_state.hpp`, `dxmt9_direct_metal_encoder.mm`; `TracingGpuRetirement.tla`, `tracing_gpu_*_spec.cpp`, `tracing_gpu_smoke.mm` | Apple M1 `MTL4CommitFeedback` & `MTL4CounterHeap` pass; `DrawBoundary` unsupported & live timeout injection pending. |
| `R-HARN-TRACE-11.1`–`11.8` | External address/register probes, perf rings, owned attach/detach | `tracing_external.py`; `test_tracing_external.py` | Portable fixtures only; Linux `perf`/macOS breakpoint adapters remain unavailable/unqualified. |
| `R-HARN-TRACE-12.1`–`12.6` | Overview track, slice-to-SQL links, immutable SQLite provenance | `tracing_store.py`, `tracing_consumer.py`; `test_tracing_store.py` | Native counter/SQLite round-trips pass (legacy producers keep compat output); live Wine overhead remains open. |
| `R-HARN-TRACE-13.1`–`13.5` | Shared GPU endpoint sources, common CPU/wait records, SQL source keys | `dxmt9_trace.cpp`, `tracing/session_state.hpp`, `tracing_store.py`; `tracing_production_capture_gpu_spec.mm` | Native Metal fixture qualifies; fresh Wine contention & observer-overhead checks remain open. |
| `R-HARN-TRACE-14.1`–`14.5` | Atomic query-ledger/frame/append snapshot projections | `dxmt9_perf_snapshot.hpp`, `perfetto_export.cpp`, `tracing_store.py`; `tracing_runtime_spec.cpp` | 204 snapshot fields pass native/SQLite round-trip; live Wine overhead remains unqualified. |
| `R-HARN-TRACE-15.1`–`15.6` | Shared acquired reports, process counters/histograms, PE sampler/recorder transport | `d3d9_pe_thread_sampler.hpp`, `observations/value_batch.hpp`, `tracing_store.py`; `test_tracing_store.py` | Native/SQLite fixtures cover all families; live trace-window capture & Wine overhead remain separately qualified. |
| `R-HARN-TRACE-16.1`–`16.6` | Bounded producer pairs, optional async spool worker, durable completion proof | `tracing/batch_transport.hpp`, `qualify_trace_observer.py`; `TracingBatchTransport.tla`, `tracing_concurrency_spec.cpp` | TLA+/TSan/exhaustion fixtures pass; matched live Wine/Metal overhead remains unqualified. |
| `R-HARN-TRACE-17.1`–`17.6` | Independent CPU/wait/PE/log/structural-SQL consumers & selection provenance | `util/log/log.cpp`, `dxmt9_perf_counters_report.cpp`, `tracing_consumer.py`; `test_tracing_store.py`, `tracing_batch_spec.cpp` | Deferred/async × dual/trace-only/failed-legacy fixtures pass; PE raw QPC stays without native alignment. |
| `R-HARN-TRACE-18.1`–`18.7` | Trace artifact inventory, zstd archive/restore, bounded resolution | `retain_trace_artifacts.py`, `retention_{archive,resolver}.py`; `test_trace_retention*.py` | File eviction & archive resolve pass; bundle eviction, DB/Perfetto adapters & auto recovery remain open. |
| `R-HARN-TRACE-20.1`–`20.9` | Triggers, `AF_UNIX` control socket, `xctrace` sidecar, CLI, built-in MCP | `trigger_policy.{hpp,cpp}`, `dxmt9_trace_triggers.{hpp,cpp}`, `dxmt9_trace_control.{hpp,cpp}`, `tracing_sidecar.py`, `trace_ctl.py`, `trace_mcp_server.py`, `TracingHresultSemantics.lean`, `TracingTriggerSidecar.tla` | partial: deterministic native/Python tests and `F-TRACE-2.1`/`F-TRACE-2.2` models pass; live Wine capture pending. |
