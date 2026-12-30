---
type: "Spec"
title: "Policy Screening: Discrete Structural Cost & Time-Axis Break-Even Sensitivity"
description: "Two-track offline screening contract separating deterministic production C++ structural cost accounting from interval-based time-axis break-even sensitivity analysis."
tags: [specs, verification, policy-screening, cost-hunt, sensitivity]
---

# Policy Screening: Discrete Structural Cost & Time-Axis Break-Even Sensitivity

## Overview

This specification defines a two-track offline screening contract for scheduling,
chunk-cut, query-flush, spin-wait, and deferred-CB policy changes across
orthogonal workload families before running live Hadron or CrossOver A/B suites.
Target policy knobs include `kQueryPrePublishMinRecords`,
`kCommandPrefixRecords`, `kSpinBurstTightUs`, `kSpinMissBackoffStreak`,
`kDeferredCbClosedPassTimeoutMs`, `kDeferredCbOpenPassTimeoutMs`,
`kDeferredCbEarlyKickPasses`, and `kMaxGpuInFlightPresents`.

The contract splits screening into two strictly isolated tracks:

- **Track A — Discrete Structural Cost Screener (`R-VERIF-8.15`)**: deterministic,
  zero-time-assumption paired harness under `tests/verification/hunt/` that
  executes production C++ policy and encoder code directly to measure exact
  structural costs and secondary memory/batching amplification.
- **Track B — Time-Axis Break-Even & Regime Sensitivity Screener
  (`R-VERIF-8.16`)**: non-gating offline diagnostic under
  `experiments/analysis/policy-screening/` that combines Track A's exact
  structural deltas with explicit timing uncertainty intervals to expose
  sign-flip / break-even boundaries rather than point-optimizing FPS.

Companions:

- [requirements](../requirements.md) — normative contracts (`R-VERIF-8.10`–`8.16`).
- [parent verification spec](../spec.md) — cost-guided search and evidence ladder.
- [gap tracker](../gap.md) — active implementation status.
- [backend decision log](../../backend/log.md) — recorded multi-title policy regression precedent (`05-gt3` `D3DLOCK_DISCARD` copy amplification).
- [benchmarks spec](../../benchmarks/spec.md) — clean release timing and comparison eligibility (`R-BENCH-1.3`, `R-BENCH-8.*`).
- [tracing spec](../../tracing/spec.md) — Perfetto capture qualification and clock limits.
- [offline experiment analysis](../../../experiments/analysis/README.md) — analysis directory, manifest, and retention conventions.

## Context & Boundaries

Screening separates exact production C++ structural accounting from approximate
time-axis modeling and reserves performance promotion exclusively for matched
observer-OFF wild runs:

| Component | Location | Owned Responsibility | Explicitly Excluded |
|---|---|---|---|
| Production C++ policies & encoder | `src/d3d9/pe/`, `src/dxmt9/metal/`, `src/dxmt9/resources/` | Authoritative chunking, flush, rename-ring, deferred-CB, and spin-wait behavior executed directly by Track A. | Depending on `tests/` or `experiments/analysis/`. |
| Track A driver (Discrete Structural Cost) | `tests/verification/hunt/` (extending `hunt_temporal.py` and native C++ harnesses) | Deterministic PASS/FAIL semantic oracle, hard invariant checks, and exact structural delta accounting (`dxmt9.structural-screen.v1`). | Wall-clock sleeps, heuristic latency constants, Wine/Metal runtime timing. |
| Track B analyzer (Time-Axis Sensitivity) | `experiments/analysis/policy-screening/` (outputs under gitignored `experiments/output/analysis/<analysis-id>/`) | Interval-based 3-stage queuing approximation, break-even boundary discovery, and regime classification (`dxmt9.sensitivity-screen.v1`). | `tests/` PASS/FAIL gates, `meson test`, `src/` linkage, baseline FPS claims. |
| Wild orthogonal A/B matrix | `experiments/` (Hadron ARM64/FEX & CrossOver x86_64/Rosetta) | Sole performance promotion authority via matched observer-OFF runs (`R-VERIF-1.8`, `R-BENCH-1.3`). | Relying on Track A counts or Track B intervals as measured FPS proof. |

```mermaid
flowchart LR
    Prod["Production C++ Policies & Encoder (src/)"]
    TrackA["Track A: tests/verification/hunt/ (dxmt9.structural-screen.v1)"]
    TrackB["Track B: experiments/analysis/policy-screening/ (dxmt9.sensitivity-screen.v1)"]
    Wild["Wild 4-5 Scene Observer-OFF A/B Matrix (Hadron + CrossOver)"]

    Prod -->|"direct call sites"| TrackA
    TrackA -->|"semantic pass + exact deltas"| TrackB
    TrackB -->|"survivors + danger regimes"| Wild
```

Track A **MUST** execute production C++ call sites rather than re-implementing
Lean pure functions in Python. Re-implementing abstract policy functions masks
model-to-code wiring defects — for example, unconditional `spinMissStreak_`
resets on CV wakeup inside `src/dxmt9/metal/state/dxmt9_direct_encode_queue.cpp`
(`DirectEncodeQueue::dequeueNext`,
`DirectEncodeQueue::dequeueNextWireChunkForDeferred`), or fallback
`dxmt9c_device_commit_chunk` commits bypassing `lastQueryPublishedSeq` in
`src/d3d9/pe/device/d3d9_pe_device_recorder.cpp`
(`D3D9DeviceImpl::flushPendingCommandChunk`).

## Track A: Discrete Structural Cost Screener (`R-VERIF-8.15`)

### Synthetic Workload Families

Track A **MUST** evaluate baseline and candidate configurations across five
bounded, deterministic, seeded synthetic workload families representing
orthogonal renderer behaviors:

| Family ID | Workload Shape | Primary Regression Guard |
|---|---|---|
| `heavy_occlusion` | Mid-frame `GetData(D3DGETDATA_FLUSH)` polls, post-query unrelated draws, and active occlusion hint groups (CoP-shaped). | Extra doorbell wakes, query underflushes, and premature chunk splits during occlusion grouping. |
| `cpu_bound_discard` | High `D3DLOCK_DISCARD` / UMA upload rotation under slow producer cadence (3DMark05 GT2/GT3-shaped). | Secondary copy-traffic amplification (for example, the `05-gt3` `111 -> 366 MB` regression recorded in [backend log](../../backend/log.md)). |
| `pass_fusion_sensitive` | Multi-pass MRT/depth chains with partial clears and lookahead-dependent store elision (3DMark06-shaped). | Lost pass coalescing, extra render-pass opens, and lost store elisions. |
| `micro_burst_poll` | Short draw bursts separated by regular polls and idle gaps. | State/constant re-emission overhead, wake doorbells, and spin-window budget exhaustion/reset behavior. |
| `tiny_chunk_readback` | Frequent flushes, small chunks, oversized fallback-path commits mixed with shared-ring commits, and synchronous readbacks (FFXI-shaped). | Mixed shared-ring/fallback `lastQueryPublishedSeq` underflushes, CB commit inflation, and drain stalls. |

### Exact Structural Metrics

Every metric **MUST** be collected deterministically from production C++ code
with zero sleeps and zero wall-clock inputs:

| Metric | Exact Unit | Work Denominator `W` | Production C++ Owner (`path` + symbol) |
|---|---|---|---|
| `chunk_commits`, `extra_chunk_cuts` | chunks | draws | `src/d3d9/pe/device/d3d9_pe_device_recorder.cpp` (`D3D9DeviceImpl::flushPendingCommandChunk`), `src/d3d9/pe/device/d3d9_pe_device_recorder_upload.cpp` (`D3D9DeviceImpl::TryPrePublishPendingChunkForQueryForChild`), `src/d3d9/pe/recorder/d3d9_pe_command_prefix.hpp` (`shouldPublishCommandPrefix`) |
| `doorbell_wake_count`, `doorbell_sync_count` | calls | frame | `src/d3d9/pe/device/d3d9_pe_device_recorder.cpp` (`D3D9DeviceImpl::flushPendingCommandChunk`), `src/d3d9/pe/device/d3d9_pe_device_recorder_upload.cpp` (`requestSharedRingFlushThroughSeq`) |
| `state_reemit_bytes`, `const_upload_bytes` | bytes | changed live byte | `src/dxmt9/metal/state/dxmt9_direct_encode_state.hpp` (`DirectEncodeState`), PE dirty-delta recorder |
| `discard_fresh_backings`, `upload_copy_bytes` | backings, bytes | draw | `src/dxmt9/resources/policy/dxmt9_buffer_rename_ring.hpp` (`selectDiscardRenameSlot`, `requiresChunkSealBeforeStagedLock`), `src/d3d9/wire/d3d9_shared_upload_ring.hpp` (`SharedUploadRingAllocator`) |
| `render_pass_opens`, `lost_store_elisions`, `cb_commits`, `elided_zero_work_cbs` | counts | frame | `src/dxmt9/metal/encoder/dxmt9_direct_metal_encoder.mm` (`MetalDirectBackendOps::commitSubCommandBuffer`), `src/dxmt9/metal/abi/dxmt9_deferred_cb_policy.hpp` (`canElideZeroWorkTailCb`, `classifyDeferredCbPostChunkAction`) |
| `query_underflush_events`, `query_wait_record_distance` | events (hard limit `0`), records | query | `src/dxmt9/metal/state/dxmt9_direct_encode_queue.cpp` (`DirectEncodeQueue::syncSharedFlushRequestFast`), `src/d3d9/pe/device/d3d9_pe_device_recorder_upload.cpp` (`D3D9DeviceImpl::RequestSharedRingFlushForQueryForChild`) |
| `spin_window_budget_us_sum`, `backoff_entry_count` | deterministic budget `us`, count | empty-poll sequence | `src/dxmt9/metal/state/dxmt9_direct_encode_queue.cpp` (`DirectEncodeQueue::spinWaitSharedCommandRing`), `src/dxmt9/metal/abi/dxmt9_deferred_cb_policy.hpp` (`sharedRingSpinWindowUs`, `stepSpinMissStreak`) |

`spin_window_budget_us_sum` sums the configured
`sharedRingSpinWindowUs(streak)` budget across simulated empty-poll steps and
**MUST NOT** call OS sleep or real timer APIs.

### Paired Evaluation & Output Contract (`dxmt9.structural-screen.v1`)

1. Baseline and candidate policies **MUST** execute from identical fresh state
   over identical seeded input streams (`R-VERIF-8.11`).
2. The semantic oracle and hard invariants (`query_underflush_events == 0` and
   zero warm-path C++ heap allocations per `R-VERIF-8.10`) **MUST** pass before
   cost scoring; any violation emits `status = "correctness_fail"`.
3. Output JSON (`schema = "dxmt9.structural-screen.v1"`) **MUST** retain raw
   counts, normalized `C/W`, paired deltas `(C_candidate - C_baseline) / W`,
   per-family worst-case regressions, seed/input SHA-256 provenance, and closed
   status `pass | cost_warning | correctness_fail`.
4. Valid worst-case stress seeds **MAY** graduate into `benchmarks/seeds/` for
   isolated `-O3 -DNDEBUG` `dxmt9-bench` runs (`R-BENCH-8.1`–`8.6`).

## Track B: Time-Axis Break-Even & Regime Sensitivity Screener (`R-VERIF-8.16`)

### Role & Hard Anti-Goals

Track B consumes Track A's exact structural deltas (`chunk_commits`,
`doorbell_wake_count`, `doorbell_sync_count`, `cb_commits`,
`upload_copy_bytes`, `render_pass_opens`, `spin_window_budget_us_sum`) and feeds
them into a lightweight analytical and 3-stage queuing approximation (`PE Producer -> Encode Worker -> Metal GPU Queue`).

- Track B **MUST** map sign-flip / break-even boundaries across workload regime
  axes `(pe_chunk_gen_us, encode_us, gpu_cb_us, chunk_interarrival_us, sync_query_rate)` over explicit timing uncertainty intervals.
- Track B **MUST NOT** emit single-point "optimal" policy constants targeting
  `+-0.5%` to `+-1%` FPS, because host/runtime timing uncertainty exceeds that
  effect size by an order of magnitude.
- Track B **MUST NOT** claim Metal driver scheduling fidelity, thermal
  throttling behavior, FEX/Rosetta JIT jitter, or TBDR tile-bandwidth contention.

### Uncertainty Interval Parameters

Track B **MUST** sweep explicit bounded intervals rather than hardcoding
unqualified point constants:

| Parameter | Default Interval | Role in Approximation |
|---|---|---|
| `t_doorbell_us` | `[2, 25]` | Bridge wake/sync doorbell dispatch overhead per added call. |
| `t_cv_wake_us` | `[5, 40]` | Condition-variable park/wake latency when spin budget misses. |
| `t_cb_commit_us` | `[20, 180]` | Metal 4 command-buffer creation/commit/feedback overhead per added CB. |
| `t_pass_split_us` | `[15, 120]` | TBDR load/store and encoder-switch penalty per added render-pass open. |
| `bw_copy_gb_per_s` | `[20, 120]` | Effective memory bandwidth converting Track A's exact `upload_copy_bytes` delta into a first-order copy penalty bound. |
| `cpu_contention_factor` | `[1.0, 2.5]` | Multiplier amplifying worker spin cost under FEX/Rosetta P-core sharing. |

### Optional Coarse Calibration Input Contract

Track B **MAY** ingest coarse frame-level aggregates (`present-work-v1`,
`dxmt9-pe-producer-frame`, or observer-OFF `dxmt9.log` summaries) solely to
anchor workload-regime bounding boxes. When used, it **MUST** record source
paths, SHA-256 digests, and qualification status in
`experiments/output/analysis/<analysis-id>/manifest.json` per
[offline experiment analysis](../../../experiments/analysis/README.md).

Track B **MUST NOT** replay incomplete or lossy `engine.pftrace.raw.jsonl`
event joins as counterfactual chunk-split timelines
(`agents/rules/trace_perfetto.rules.md`). Default observer-ON `overview` traces
lack per-chunk record counts, query-poll spans, and policy-independent chunk
boundaries, and may contain dropped or unmatched events.

### Regime Classification Output (`dxmt9.sensitivity-screen.v1`)

Output JSON (`schema = "dxmt9.sensitivity-screen.v1"`) **MUST** bind the source
Track A artifact digest, swept parameter intervals, and per-regime-cell
classification from the closed enumeration:

| Label | Definition |
|---|---|
| `strictly_positive` | Estimated delta is beneficial across `>= 95%` of swept interval points in the regime cell. |
| `regime_sensitive` | Sign flips inside the swept uncertainty interval; output **MUST** name the break-even condition and dominant sensitive axis. |
| `strictly_negative` | Estimated delta regresses across `>= 95%` of swept interval points in the regime cell. |
| `structural_veto` | Track A exceeded a structural amplification guard (for example, `upload_copy_bytes` or `render_pass_opens` cliff) regardless of queuing overlap. |

## Promotion Boundary & Explicit Exclusions

Policy changes follow a two-stage screening-to-qualification workflow:

1. **Offline screening (Track A + Track B)**: reject wiring defects, structural
   amplification cliffs, and sign-flip danger regimes before burning wild run
   slots.
2. **Live orthogonal A/B matrix**: any surviving candidate **MUST** pass a
   matched observer-OFF 4–5 scene wild matrix covering orthogonal regimes (for
   example, CoP Day, 3DMark05 GT2/GT3, 3DMark06 HDR1 or Heaven, FFXI, and SFIV
   across Hadron and CrossOver) before performance claims or default policy
   promotion (`R-VERIF-1.8`, `R-BENCH-1.3`).

Explicit exclusions (outside both tracks' claims):

- ARM64/x86 weak-memory ordering and arbitrary C++ data-race freedom.
- Metal driver internal scheduler jitter and command-queue preemption.
- Apple Silicon thermal throttling and clock-scaling variance.
- FEX/Rosetta JIT recompilation pauses and guest-thread scheduling jitter.
- TBDR tile-bandwidth contention, shader ALU cost, and final GPU pixel fidelity.
- Observer-ON FPS claims or single-title benchmark extrapolation.

## Verification

| Requirement | Boundary & Check | Runner / Isolation |
|---|---|---|
| `R-VERIF-8.15` | Deterministic replay of all five synthetic workload families directly against production C++ policy/encoder code; semantic oracle and hard invariants (`query_underflush_events == 0`, zero warm-path C++ heap allocations); `dxmt9.structural-screen.v1` schema and paired-delta audit; zero sleeps or Wine/Metal dependency. | `tests/verification/hunt/` (Meson/Python deterministic audit; stress seeds graduate to `benchmarks/seeds/`). |
| `R-VERIF-8.16` | Analytical monotonicity and boundary sanity checks (zero structural delta yields neutral output, increasing `t_pass_split_us` or decreasing `bw_copy_gb_per_s` shifts break-even monotonically, `structural_veto` overrides queuing overlap); `manifest.json` input SHA-256 checks; isolation check verifying zero linkage from `src/` and zero registration as `meson test` correctness gates. | `experiments/analysis/policy-screening/` (outputs in gitignored `experiments/output/analysis/<analysis-id>/`). |
| Spec hygiene | Frontmatter, relative links, index coverage, gap row limits, and whitespace checks. | `bash scripts/run_python.sh scripts/check/audit_specs_hygiene.py --strict-gaps`. |
