---
type: "Spec"
title: "Tracing Clocks and GPU Timing Spec"
description: "PE QPC direct endpoint point brackets and built-in Metal GPU timestamp collection."
tags: [specs, tracing, clocks, gpu, metal, spec]
---

# Tracing Clocks and GPU Timing Spec

Consolidated clock and timing specification for PE QPC endpoint calibration
(`R-HARN-TRACE-3.1`, `4.3`, `9.6`) and built-in Metal GPU timing (`R-HARN-TRACE-10.1`–`10.7`).

---

## PE QPC Point Calibration

Owns the PE implementation detail for R-HARN-TRACE-3.1, 4.3, and 9.6.
The trace profile's 1000 ns qualification limit remains unchanged.

### Failure being corrected

The earlier batch sampled QPC around the entire transport call and reused that
call's calibration for the next chunk. Its measured error was 3383–8292 ns on
x86 and 2708–5725 ns on x64. More fundamentally, all six chunk endpoints in
each capture lay outside those previous-call validity ranges. Lowering a
reported uncertainty alone could not qualify them. The point protocol below
removes that uncovered-range dependency and shortens the observed bracket.

### Observation protocol

With PE tracing explicitly enabled, each chunk endpoint observes:

1. A minimal unix bridge probe reads the native monotonic clock and returns.
2. PE reads the original `QueryPerformanceCounter` value.
3. A second unix probe reads the same native monotonic clock.

Program order encloses that QPC observation between the two native samples.
Both probes and batch admission must agree on the session generation and
native thread identity. The unix owner assigns the normal session thread
track; a native TID is metadata, not a trace UUID.

The bounded selection rule tries at most eight candidates per endpoint,
stopping on the first candidate whose conservative uncertainty is at most
1000 ns. If all valid candidates are slower, it retains the smallest observed
bracket with its actual larger uncertainty. A failed calibration does not
license extrapolation, a fabricated timestamp, or a complete trace claim.

The selected QPC read defines the observed endpoint. Sampling can displace the
endpoint relative to the underlying chunk call; its overhead is not subtracted
from elapsed scope time. The opt-in budget is at most 32 clock-probe bridge
calls and one two-event batch per chunk. There are no per-draw bridge probes.
The disabled path retains the existing cached boolean gate.

### Representation and error

Batch ABI v2 carries each endpoint's original QPC tick, native lower/upper
bounds, host resolution, and common generation/thread identities. It replaces
the previous-call calibration that could not cover the next chunk's endpoints.
PE and unix binaries must be rebuilt together through the generated bridge.

The mapped event uses the integer midpoint of its native bracket. Its declared
uncertainty is at least:

```text
ceil((host_after_ns - host_before_ns) / 2)
  + ceil(1_000_000_000 / qpc_frequency)
  + host_resolution_ns
```

The `point_bracket` calibration applies only to its exact original QPC tick:
`source_before == source_after == valid_begin == valid_end == source_ticks`.
Every begin/end owns a distinct calibration ID. The retained affine coefficients
describe that point only; they do not authorize interpolation between events.
No equal-rate or drift assumption is needed to bound the observed native time.

Raw and native Perfetto annotations retain QPC ticks, source API/unit,
calibration identity, native bracket, resolution and uncertainty. Normalization
checks the midpoint, point validity, declared frequency, minimum error,
generation and event/metadata agreement. It rejects a different source tick,
underclaimed uncertainty, missing mapping or an error above the frozen policy.
High-error observations remain available for diagnosis.

The earlier x86/x64 captures documented in [evidence](../gap.md#requirement-evidence-matrix) remain failed
historical evidence. New captures must independently pass the native Trace
Processor, source identity, coverage, loss and clock gates.

### Qualification

Apple M1 / macOS 27.0.1, Sikarugir `sikarugir-cx-24.0.7`, the self-checking
`wine_triangle.cpp` fixture, and a 500 ms `timeline --trace-include-pe` window:

| Lane | Repetitions | PE endpoints | Declared error | Result |
|---|---:|---:|---:|---|
| Wine x64 | 3 | 18 | 247–810 ns | All mapped; zero loss; pinned TP qualified. |
| Wine x86 / WoW64 | 3 | 18 | 476–956 ns | All mapped; zero loss; pinned TP qualified. |

Every capture has 43 events including six PE endpoints, each with its own
point calibration. First and last endpoints require no preceding/following
batch. The native consumer validates original source tick/API/unit, midpoint,
bounds, uncertainty, native track and guest identity annotations. The frozen
clock-error policy remains 1000 ns. An additional first x64 capture qualified
at 247–560 ns. No out-of-range observations were removed to obtain these results.

Three matched baseline/timeline pairs per architecture (12 runs) all pass and
produce `actual.bmp` SHA-256
`e1a0b87d3e0ad47602a8dbc2983e5105aeeb9ccca3501ad1974c678545b97567`.
They qualify output and capture correctness. The wrapper's 1.5 s dwell and
catalogue wall time do not measure application throughput or probe overhead.
The bounded probes can perturb chunk duration and select a later endpoint;
these results do not establish negligible observer cost or arbitrary guest
function durations.

The existing prefix failed before tracing/device initialization with
`CreateWindowExA` / `The explorer process failed to start.` on both baseline
and requested tracing. Those failed attempts are retained. A fresh isolated
`experiments/prefixs/tracing-pe-clock-v2` prefix using the same accepted runtime
passed all runs above; the old prefix was not rebuilt or deleted.

Deterministic validation includes 62 Python tests; native tracing and install-name
checks pass SDK-on 19/19 and SDK-off 18/18. The SDK is restored on afterward.
The native producer round-trip preserves 52 events including two synthetic
24 MHz QPC endpoints and passes pinned Perfetto v58.2 Trace Processor queries.
All four canonical directories build, and generated bridge headers match
byte-for-byte across native, x86_64 unix, x64 PE and x86 PE. The PE compile-command
audit finds no SDK sources/includes. Existing concurrent lifecycle tests and
model/code binding checks pass; this repair adds no session storage owner or
lifetime state and does not claim a new full TLC run.

Negative fixtures cover malformed wire bounds/version/identity, arithmetic
and calibration-ID overflow, underreported uncertainty, non-midpoint values,
wrong source ticks/API/unit, frequency/session mismatch, and 1000 ns policy
failure. High-error points remain valid partial observations but cannot qualify
complete attribution. Fractional QPC frequency and large-offset serialization
fixtures prevent false rejection from rounded affine coefficients.

Local ignored evidence root: `experiments/output/tracing-pe-clock-fix/`.
`wine-evidence.json` links every attempt and raw endpoint; `matched-results.json`
records all 12 controls; `provenance-verification.json` verifies every matched
manifest artifact digest and the five binaries actually staged for each run.
`abi-lockstep.json`, `python-final-tests.log`, `sdk-on-final-tests.log`,
`sdk-off-tests.log`, and `dxmt9-tracing-runtime-3451/{normalized,consumer}.json`
retain the remaining checks. The six matched trace IDs are:

- x64: `c3bbfda604094d1da6693438c5b7eeec`,
  `659fbde105824fe18c7a05a2a3752603`, `411ddc79c7044bd6b07f5c448d6186b8`.
- x86: `004ee0b44f7b4cd59d7fbfbab566f594`,
  `df5cfe9bd0774cfd81040e7a4c76aff4`, `8f47350c1e174789b0e56ab49c39a8fe`.

The reproducible catalogue command (use the x86 wrapper for WoW64) is:

```sh
scripts/run_python.sh scripts/run_apps/run_experiment.py run conf-d3d9-triangle \
  --wine-id sikarugir-cx-24.0.7 \
  --wine-root "$PWD/experiments/wine/sikarugir-cx-24.0.7" \
  --prefix "$PWD/experiments/prefixs/tracing-pe-clock-v2" \
  --binary "$PWD/experiments/output/tracing-acceptance/wine-triangle-x64.exe" \
  --timeout 60 --trace-profile timeline --trace-include-pe \
  --trace-duration-ms 500 --output-suffix pe-clock-v2-review
```

The repair artifact inventory contains 212 files. Its SHA-256 is
`5175f1f974f333ebf32a0f6d9d5960fb04c9dcfb0232a988c1f6195cba79f7ca`
(`experiments/output/tracing-pe-clock-fix/artifact-inventory.json`).

---

## Built-In GPU Timing Contract

Implements R-HARN-TRACE-10.1–10.7 in [requirements](../requirements.md), extending
the [tracing architecture](../spec.md). This is the intended contract, not a claim
of implemented integration. Status belongs to [gap](../gap.md).

### Ownership and Measurement Levels

The unix collector owns capability selection, bounded sample storage, timing
metadata and validation. Queue/encoder code exposes actual work bindings and
normal completion facts without transferring scheduling or lifetime authority.
The Perfetto adapter consumes normalized POD results; the collector must not
depend on SDK types. Metal objects remain in unix/provider code.

| Level | Measurement source | Meaning and limits |
|---|---|---|
| Command buffer / pass | `MTL4CounterHeap` timestamp samples resolved at command-buffer completion. | Driver-reported execution interval for that command buffer/pass; not submit-to-callback latency or displayed frame time. |
| Encoder/pass-stage | Timestamp counter samples at supported encoder/pass stage boundaries. | Interval between the declared sampling points; not automatically whole-pass duration or exclusive stage cost. |
| Draw detail | Separately selected timestamp sampling where the device/API supports the required points. | Intrusive bounded diagnostic; absence of support remains unsupported. |

Command-buffer timing is the initial integration surface. Detailed sampling
requires its own capability and overhead qualification before admission. The
profile freezes requested levels, required/optional status, scope selectors,
per-window sample limits and resolve policy before arming. Preflight records
the actual device/OS, counter set and sampling-point support. Existing support
for timestamps at stage boundaries does not imply arbitrary per-draw support.

No pass splitting, extra production submission, query-result substitution or
scheduling policy change is permitted merely to make an unsupported scope
measurable. Any sampling barrier or diagnostic resolve command that is used
must be declared and costed, and must preserve production semantics. Hardware
performance-counter analysis remains a separate source from timestamp timing.

### Bounded Storage and Asynchronous Retirement

```mermaid
flowchart LR
    A[Reserve sample slot and generation] --> B[Encode supported sampling points]
    B --> C[Normal command-buffer submission]
    C --> D[Observe normal GPU completion]
    D --> E[Resolve and validate on diagnostic path]
    E --> F[Consume or explicitly discard result]
    F --> G[Recycle after GPU and CPU users finish]
```

Reserve diagnostic capacity before encoding the sampled work. Both endpoints
and their metadata must have capacity; otherwise omit the scope and record
loss, rather than emit an apparently complete one-ended interval. The slot key
contains session, queue and allocation generations, not only an index or frame
number. Multiple queues, split/shared command buffers and out-of-order callback
delivery retain their actual ownership mappings.

Completion-critical callbacks may publish bounded readiness/identity records;
they must not call the SDK, allocate resolve buffers, format text or write files.
An allocating Metal resolve runs on a diagnostic path after the applicable GPU
work completes. A GPU resolve command, if used, participates in the same lifetime
proof: completion of sampling alone is insufficient while resolve still writes.
Expensive CPU decoding/export occurs outside the measurement corridor.

Capacity exhaustion drops new measurement work with explicit counts and affected
identities; it never blocks rendering or overwrites pending samples. Source-specific
unavailable/sentinel/error endpoints remain invalid until resolved or classified;
CPU callback time is never a replacement endpoint. Failed command buffers cannot
silently contribute successful normal-workload timing.

Closing a capture stops new sample admission but does not release outstanding
GPU resources. GPU-enabled sessions extend the engine session's draining condition
to include pending timing results and CPU readers. Finalization may await natural
completion on the diagnostic control path within its declared deadline; it must
not force a queue/device idle or change production wait predicates. On timeout,
mark the trace incomplete and quarantine storage until GPU/CPU access ends.
Explicit discard retires a result, not permission to free live backing storage.
Late callbacks and reset/device-failure paths must be checked against generations.

### Normalized Observation

| Field group | Required meaning |
|---|---|
| Identity | Run/session generation, device/queue incarnation, command-buffer ID, optional encoder/draw scope, slot generation. |
| Source | API/counter set, measurement level, start/end sampling points, stage/barrier/resolve policy. |
| Time | Reported endpoint values, units and conversion precision, clock-domain ID; retain raw device ticks when supplied. |
| Calibration | Mapping ID, observations, valid range, scale/offset and uncertainty, or explicit absence of a mapping. |
| Result | Validity/reason, completion status, selected/observed/lost counts and source-record references. |

Command-buffer API times and counter timestamps may have different units or
epochs. Apply [clock qualification](../spec.md#5-clock-and-metric-qualification)
per source; do not infer equivalence from conversion to nanoseconds. A supported
paired CPU/GPU timestamp API may supply calibration observations, subject to
the same range/error checks. Callback timestamps cannot calibrate GPU completion
exactly because CPU scheduling and callback delivery add unknown delay.

Invalid calibration prevents placement on the shared CPU/GPU time axis. A
valid same-domain duration may still be reported separately with that limitation.
Nonmonotonic endpoints, source error sentinels and mappings outside their valid
range fail the dependent metric. Measured zero is distinct from unavailable
data, following the actual source's sentinel and resolution contract.

### Perfetto Interpretation

Use explicit GPU tracks keyed by device/queue and qualified work identity.
Scopes that can overlap use tracks or lanes that preserve overlap; they must
not be serialized into artificial non-overlapping work. CPU submit events link
to their actual command buffer, and encoders link through explicit membership.
CPU completion observation remains a separate event on its native thread.
Xcode replay intervals retain their separate run/capture identity.

Interval length is elapsed GPU time between named points. Summing overlapping
intervals does not yield device busy time; even an interval union requires a
declared coverage population and does not prove unobserved queues were idle.
Stage samples may overlap pipeline work and must not become exclusive shader
cost. Uncalibrated cross-source ordering, removable cost and display latency
must not be inferred. Timestamp timing alone provides no occupancy, bandwidth
or cache-miss attribution.

### Verification and Admission

| Requirements | Evidence |
|---|---|
| 10.1–10.2 | Capability fixtures, unsupported-level rejection, disabled-path checks, actual source/boundary labels and sampling-budget enforcement. |
| 10.3–10.4 | Model/code binding for slot reservation, GPU writes/resolve, CPU readers and reuse; stale callback, cancellation, reset, overflow and timeout counterexamples; no profiling-induced render waits. |
| 10.5–10.6 | Known-clock fixtures and invalid mapping/sentinel cases; split/shared-CB, multi-queue overlap and delayed-result tests; pinned Trace Processor checks of GPU tracks and flows. |
| 10.7 | Bounded actual-device command-buffer and supported detailed-sampling runs; paired OFF/ON CPU/GPU overhead and sample-loss reports; same-input image/query checks. |

Pure normalization uses deterministic tests. Concurrent sampling storage and
asynchronous retirement require R-VERIF-1.1–1.4 model/code evidence. Sampling
must preserve render output and production query/lifetime semantics; any change
to those behaviors additionally requires applicable R-VERIF-1.5–1.8 refinement
and GPU-oracle evidence. A visually plausible timeline cannot qualify storage
safety, timestamp accuracy or observer-OFF performance.
