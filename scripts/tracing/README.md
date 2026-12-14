# scripts/tracing

Perfetto normalization, consumer qualification, external/xctrace symbolication,
observer gating, and evidence-aware artifact retention scripts.

- `tracing_normalize.py`, `tracing_consumer.py`, `tracing_external.py` —
  normalize observations, qualify native Perfetto traces against
  `tracing_toolchain.lock.json`, and validate external probe evidence. See the
  [CPU tracing](../../agents/skills/cputrace/SKILL.md),
  [GPU tracing](../../agents/skills/gputrace/SKILL.md), and
  [Perfetto rules](../../agents/rules/trace_perfetto.rules.md).
- `tracing_store.py` — publish immutable observation bundles and provenance
  into SQLite stores (`observations.sqlite`).
- `tracing_toolchain.lock.json` — pinned Trace Processor digest/version lock for
  native trace qualification.
- `qualify_trace_observer.py` — gate repeated observer-off/deferred/async
  workload evidence against a separately frozen numeric budget file.
- `observe_darwin_thread_cpu.py` — externally query the native commit-entry
  thread through `build/tools/dxmt9-thread-cpu` for calibrated CPU receipts. See
  [native thread CPU receipts](../../docs/performance/present-pacing/present-pacing-pe-native-thread-cpu.268.md).
- `symbolicate_xctrace_pe.py` — symbolicate xctrace PE PCs and validate
  `dxmt9-pe-module-map` / sampler coverage.
- `retain_trace_artifacts.py` — explicit evidence-aware inventory/plan/apply/restore;
  protects citations, pins, lifecycle evidence, and live owners. See
  [retention workflow](../../experiments/analysis/retention.md).
- `retention_resolver.py` — shared-lease, digest-bound archive reads and source
  availability verification without persistent restored copies.
- `retention_archive.py` — bounded zstd archive and exact restore verification;
  never deletes source artifacts.
