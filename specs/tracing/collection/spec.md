---
type: "Spec"
title: "Tracing Collection, Acquisition, and Diagnostic Consumers"
description: "Bounded trace producers, asynchronous drain, independent collectors, shared acquisition, query/counter snapshots, and diagnostic consumers."
tags: [specs, tracing, collection, observations, spec]
---

# Tracing Collection, Acquisition, and Diagnostic Consumers

Consolidated specification covering `R-HARN-TRACE-13.*`–`17.*`. Implements
[requirements](../requirements.md) alongside the [tracing spec](../spec.md);
evidence and status live in [gap](../gap.md#requirement-evidence-matrix).

---

## Bounded Trace Producers and Asynchronous Drain

Defines R-HARN-TRACE-16.1–16.6 as an extension to the
[engine capture lifecycle](../spec.md#63-session-ordering) and
[shared diagnostic consumers](#shared-diagnostic-consumers). This is a target
contract; implementation and qualification are tracked in [gap](../gap.md).

### Modes and ownership

Deferred mode retains bounded records and serializes after the measurement
window closes. It remains the default and the capture-only observer control.

The integrated async topology persists owned binary batches during collection.
Canonical GPU lane assignment, cross-batch relations and native Perfetto export
require the whole captured session and run on the diagnostic controller after
close. The spool worker performs persistence and recycling; it does not stream
an independently projected native timeline. Both threads are diagnostic owners,
and neither may invoke production work to expedite completion.

The frozen `transport` object selects `mode` (`deferred` or `async`),
`batch_events` (default 64, maximum 4096), `service_interval_ms` (default 10,
maximum 1000) and `transport_events` (default 16384, maximum 65536, at least
four batches). The default async layout has 64 producer pairs and two 4096-event
whole-report slots. A slow consumer causes explicit loss instead of blocking a
producer. Receipts disclose the actual producer/report capacities and spool
digest. Deferred mode creates no spool worker or spool artifact.

The configured byte envelope charges retained events, async transport and a
conservative 8192-event reservation for process-wide full-report scratch. Raw
spool size is bounded by the retained-event ceiling. Cold canonical copies and
SDK buffers retain their separately declared export bounds. Changing mode or
capacity can change retention and is not by itself an overhead improvement.
Async mode trades retained-event capacity for concurrent spool CPU, memory
bandwidth and I/O. It carries no automatic overflow fallback and no lower-cost
claim follows from thread separation. The mode is frozen in request, receipt
and experiment/test provenance.

| Owner | Responsibility |
|---|---|
| Existing collector or sampler | Acquire once at the original gate/cadence; retain population and failure semantics. |
| Producer facade | Check gate, capture observation identity/time, copy bounded POD, publish an owned batch. |
| Unix session controller | Preallocate/register, freeze budgets, own worker readiness, admission and teardown. |
| Async spool worker | Consume immutable batches and persist bounded binary event records during collection; retain ownership on partial/failed writes. |
| Diagnostic controller | After close, reconstruct the event sequence, assign canonical GPU lanes/relations, export native Perfetto and publish receipt/proof. |
| Offline harness | Verify raw/native parity, run Trace Processor, parse structural evidence and publish immutable SQLite/provenance. |

Only async mode starts a worker, which acknowledges spool readiness before
collection. Deferred mode retains bounded events and creates no worker or spool
artifact. SDK-off and runtime-off paths create no tracing worker. Native
Perfetto export runs after close on the controller in both modes; the async
worker does not assign GPU lanes, resolve cross-batch relations or serialize
Perfetto. The controller remains the single lifecycle authority. Record the
actual topology and all associated resource budgets.

### Producer boundary and report snapshots

Frequent events append to preallocated per-producer blocks with a single
producer and a single diagnostic consumer. Thread registration/schema interning
use the cold path or a preallocated bounded slot claim. Unknown schema/thread
or unavailable capacity produces explicit coverage loss, never lazy allocation.
Writer lifecycle admission uses one atomic `fetch_add` probe and a paired
decrement on rejection; it does not retry a CAS loop. Deferred shared-diagnostic
partition reservation uses a separate bounded four-attempt CAS protocol.

Async producers publish on the frozen batch-size threshold. The worker services
partial batches under an explicit periodic/request protocol; it cannot read a
block still owned by a producer. Notifications are coalesced on batch
publication, never issued once per event. Producer threads never spin or wait
for worker acknowledgement. Deferred mode retains its bounded event buffers
until close. Each publication path must remain nonblocking for producers.

Timestamp, source clock/bracket, order, session generation, process/thread
incarnation and work identity are captured at the observation site. Consumer
dequeue time is a separate transport metric, never the event timestamp. Borrowed
pointers, callbacks into producer state and deferred reads of mutable counters
are forbidden. No extra OS sample, percentile evaluation or renderer traversal
is introduced for the asynchronous consumer.

The full perf table reserves a bounded snapshot batch before trace projection.
Each original load/percentile result supplies both its compatibility consumer
and the snapshot, including sample counts and aggregation semantics. The
producer projects those captured values into a fixed typed batch and admits it
as one contiguous observation batch; cold export resolves display text and
native records afterward. This preserves existing sequential observation
semantics; it does not claim the whole table was acquired atomically at one
instant. Admission failure drops the trace batch as a unit while legacy
acquisition/output proceeds independently.

Trace-only string formatting, fragmentation and display conversion stay on the
cold export path after collection. In async mode the worker only persists owned
batch bytes. Existing legacy file output and its cost remain attributed to that
consumer. Opaque artifact references become valid only after the owning writer
closes/checks the artifact; this transport does not defer reads of mutable
renderer structures.

PE transport remains bounded, versioned, pointer-free and generated. Batch
publication must not add a bridge call per D3D9 operation. Native receipt time
for a PE report remains receipt time; asynchronous delivery cannot upgrade it
to a sampled-PC timestamp. Preserve LastError and guest/native identity rules.

### Publication, loss and teardown

Each async transport block follows exclusive ownership transitions:

```text
Free -> ProducerOwned -> Published -> ConsumerOwned -> Free
```

Publication release/acquire ordering exposes only initialized records. A
consumer may recycle a block only after its complete record bytes have been
persisted to the bounded spool. Blocks retain generation and publication
sequence across the handoff; stale handles cannot enter a new session. The
controller later reads the sealed spool to reconstruct the canonical event
sequence and serialize the native artifact. Delayed serialization preserves
producer tracks and original clocks rather than worker emission-time SDK macros.

All storage is budgeted: producer blocks, batch descriptors, report scratch,
schema/track registries, in-flight consumer blocks, SDK buffers, output bytes
and finalization scratch. Freeze size/time/service thresholds before arming.
A blocked async spool sink exhausts the bounded pool and records loss; it cannot
backpressure production or trigger an unbounded allocation. SDK/export failure
after close marks the final artifact incomplete.
Per-source dropped-record/batch counts and an out-of-band failure latch survive
pool exhaustion. Partial SDK/file output is retained as incomplete evidence,
not silently retried as a second successful capture.

Closing stops new admission and publishes final partial blocks only after
their admitted writers finish. Async mode then waits for published batches and
worker spool closure. The controller waits for applicable GPU observation
tickets, reconstructs events, finalizes/flushes/stops the SDK, verifies loss and
output status, and seals artifacts plus receipt. All waits occur on the
diagnostic/control path, outside loader callbacks and production locks.
Deadlines mark incomplete output; they do not permit freeing live blocks,
unloading callbacks or reusing a generation. Crash/exit without a successful
receipt remains incomplete. Tracing must never force a production queue/GPU
drain, change query predicates or wake a production wait to expedite shutdown.

Completion has a finite decision boundary. The controller first durably publishes
a candidate receipt, then checks the absolute deadline and atomically decides
complete/incomplete. A separate `receipt.json.completion.json` proof binds that
decision, generation, request digest, candidate digest and decision/deadline
timestamps. New candidate receipts set `proof_required`; a candidate alone never
qualifies. Missing, late-decision, incomplete or mismatched proofs are rejected.
Publishing the already-decided proof can itself block in filesystem I/O, so it
is outside the decision budget; there is no hard filesystem latency guarantee.
The owner stays retained and rearm remains closed until proof publication ends.
Stop callers use bounded control acquisition and observe the decision; offline
consumers additionally require the durable proof before qualifying artifacts.

### Verification and overhead qualification

| Requirements | Required evidence |
|---|---|
| 16.1–16.2 | Disabled-path audit; allocation/lock/formatting instrumentation; bounded registration/admission; no per-event wakeup; SDK-off/on topology and budget checks. |
| 16.3 | Reused mutable source fixture, original-time delayed drain, exact UINT64/percentile populations, bounded full-table batch and legacy-only/trace-only/dual-consumer parity. |
| 16.4–16.5 | Deterministic slow/failed sink, pool exhaustion, partial batch, late writer, publication/recycle race, stop/restart, stale generation and deadline fixtures; lifecycle model/code binding including intentional counterexamples. |
| 16.6 | Pinned raw/native/SQLite round trip for both modes, output-loss rejection, matched repeated workload controls and immutable experiment/test provenance. |

Extend observer lifecycle verification under R-VERIF-1.1–1.4 for publication,
recycling and shutdown; deterministic safety fixtures do not prove live timing.
Production rendering/retirement semantics are unchanged by contract. Any change
to those semantics requires the owning rendering refinement evidence first.

Compare identical acquisition/category/window selections in observer-off,
capture-only/deferred-output and asynchronous-output controls. Keep legacy
consumer selection fixed and declare whether SDK services were started. Record
event volume, logical D3D9/bridge/chunk counts, producer call cost and CPU,
worker CPU, notification count, peak memory and buffer occupancy, drain latency,
SDK/source/output loss, frame throughput and frame-time p50/p95/p99. Diagnostic
self-measurement must itself be bounded and its instrumentation declared.

Freeze numeric producer/worker/memory/loss and frame-time regression budgets
before collection, use repeated workload-qualified runs, and report dispersion
and correctness outcomes. Instrumented microbenchmarks establish emitter cost;
live Wine/Metal runs establish workload interference. A faster producer with
worse frame tails or relevant loss does not pass the workload budget. Do not
subtract estimated overhead from measured durations to manufacture a baseline.

`scripts/tracing/qualify_trace_observer.py` checks supplied repeated-control run
records against a separate numeric budget file. The budget's timezone-qualified
`frozen_at` must precede every run; it has no built-in pass thresholds. Provide
at least three matched repetitions for each of `observer-off`, `deferred` and
`async`, with identical workload/build/runtime/renderer/profile/selection
provenance, passing correctness, and source references for every metric. Each
run records complete frame-time samples and process/producer/worker CPU, memory,
buffer occupancy, notifications, bridge counts and source/SDK/output loss.
Unavailable metrics remain absent and fail the gate. The tool consumes evidence;
it does not run Wine workloads or promote native fixtures to workload evidence.

---

## Independent Collectors and Shared Observation Records

R-HARN-TRACE-17 complements [bounded transport](#bounded-trace-producers-and-asynchronous-drain).
R-HARN-TRACE-15 report fan-out is compatible behavior, not proof that acquisition
is independent of a legacy file or that individual samples are available.

### Ownership and selection

The existing collector owns acquisition, windows, sample cadence and populations.
Its consumer selection is independent: legacy-only, trace-only, or both. Explicit
detail selection remains required; the default overview never enables expensive
samplers, memory map walks or renderer traversals. Failure to open a legacy CSV
must not disable a selected trace consumer. SDK-off legacy behavior is preserved.
Trace-only selection without an available trace session must fail visibly rather
than create an apparently successful empty file.

CPU/wait producers copy their existing row and endpoint brackets into bounded
owned records. No trace-only formatting runs while holding a production mutex.
Cold consumers derive legacy-compatible fields and native endpoints from that
copy, preserving failed brackets and the difference between wall and CPU time.
The full perf report publishes an immutable all-or-nothing trace batch from the
same loads and percentile evaluations used by the compatibility report.

### Raw samples and semantic reports

The PE sampler publishes a versioned pointer-free sample record containing PC,
sample ordinal, target thread incarnation, source clock frequency and bracketing
times, outcome and population counters. Copy context while suspended, resume the
target before bridge/output work, and preserve LastError. Native receipt time
is a separate field; unqualified QPC samples remain on their declared source
clock and must not become native-time slices. Suspend/context/resume failures,
overflow and omitted samples remain queryable. The sampler performs no second
SuspendThread/GetThreadContext acquisition for an additional consumer.

The binary payload is encoding 4 with explicit byte length and little-endian
unsigned fields: `cpu-supply-row-v2`, `wait-row-v2`, `pe-pc-sample-v1` and
`pe-pc-population-v1`. Encoding 5 contains individual endpoint brackets.
Cold native export supplies named exact integer annotations; SQLite retains
both original bytes and typed fields. PE population summaries are attempted
after sampler join, without an extra sample. Resume failure prevents further
bridge/output work; legacy snapshots retain its failure/omission counters.
Population omissions and native transport losses are separate counts. A closed
session rejects raw samples rather than counting them as accepted.

Query and queue reports may reuse bytes already required by a legacy consumer;
structured facts must have source/schema/record identity and original observation
semantics independent of log-level filtering. Do not claim report timestamps are
original query execution times. Signposts and external Instruments captures keep
separate acquisition and qualified joins.

### Structural renderer evidence

Draw/encoder, PSO and resource diagnostics project bounded owned
structural records at their existing observation site. Native source keys link
to directly imported SQLite rows without requiring a successful intermediate
JSON/CSV file. Preserve field order, exact integers, record identity, completeness
and schema. Legacy exports are optional consumers of the same acquired data;
images, shader source, binary captures and control/receipt files remain artifacts.
No worker may retain borrowed renderer pointers or traverse mutable state later.

### Verification and provenance

Tests cover legacy-only/trace-only/dual consumers, unwritable legacy paths,
SDK-off, bounded exhaustion, stale generations, source mutation after publication,
raw PE failure/population fields, structural imports without files and exact
native/SQLite values. Experiment and conformance provenance freezes collector
selection and transport mode/budgets and retains losses and incomplete captures.
R-HARN-TRACE-16 ownership/model and matched overhead requirements apply. Record
implementation and measured workload qualification separately in the gap/evidence
matrix; fixture success alone does not establish live Wine overhead.

---

## Shared Observation Acquisition

Implements R-HARN-TRACE-13.1–13.5 in [requirements](../requirements.md).

### Ownership

Acquisition is SDK-independent. A result is immutable after publication; output
adapters do not remeasure it. CPU events remain bounded POD records. GPU results
are cached on the actual retained Metal object, avoiding address-keyed global
registries and stale handle reuse. A command buffer owns one endpoint result;
a counter buffer owns bounded single-use adjacent timestamp pairs. Neither
source stores a reference back to its Metal owner.

Existing encoder diagnostics own attachment allocation and production retention.
When both consumers request encoder timing, the trace reserves a generation-
qualified ticket that retains the existing buffer and indices instead of adding
a second attachment. Trace-only capture retains its own bounded buffer. Both
resolvers consume the same cached pair after their completion evidence. Closing
a trace cannot release the legacy owner; closing a legacy encode session cannot
release a trace ticket's retained buffer. Existing quarantine gates still apply.

Source storage is installed only for an admitted trace consumer, before GPU
submission. Legacy-only capture keeps its direct command-buffer read and bulk
counter resolve. A copied Objective-C block owns the C++ source storage without
registering duplicate Objective-C classes when native fixtures link the private
library more than once. Source publication serializes concurrent readers on the
diagnostic path. It must never wait for GPU completion or change command submission. Per-pair resolution
can cost more CPU than the old legacy bulk resolve; sharing is a correctness and
redundancy change, not an unmeasured performance improvement.

### CPU and wait consumers

Legacy gates and frame windows remain authoritative for detailed acquisition.
Adapters reuse the acquired CPU/wait record and retain its source row key. Native
CPU queries are not repeated. Wait endpoints retain acquisition and CV semantics;
the native projection is a counter at result observation, not a reconstructed
wait slice. It captures the trace generation at wait entry to reject late old
work after rearm. CPU counters are timestamped immediately before the existing
native CPU query. Original CLOCK_MONOTONIC/steady-clock endpoints stay in the
supplemental row; the projection does not declare a cross-clock mapping. Missing
CPU queries do not become measured zero.

Raw compatibility output is retained for strict independent analyzers. The
existing normalization/store pipeline imports it into observations.sqlite.
Source acquisition version and selected consumers accompany the evidence.
Trace admission, capacity and closure remain independent of legacy coverage.
The raw header records acquisition_version, trace_attempted and trace_accepted;
filtered categories are not accepted. Native counter annotations and normalized
SQL arguments carry observation_source and the one-based observation_record.
These row ordinals are join candidates only for complete, zero-incomplete source
exports from the proven same process/attempt and immutable source artifact.
Unqualified clocks or process identity are not repaired by matching row numbers.
Detailed phase and wait-state rows remain in SQL; native counters supplement the
existing engine timeline. No collector knob or parser is retired here.

### Acceptance

Exercise concurrent consumers against a counting source; require one physical
read and identical endpoints, including invalid results. Exercise actual Metal
shared attachments with legacy-only, trace-only and simultaneous consumers.
Close the trace before GPU completion and verify late resolve, retained ownership
and rejection of stale tickets. Run SDK-off/on focused tests and lifecycle TLC.
Native/SQLite round trips must retain source keys and acquisition metadata.
Matched Wine workload controls are required before claiming reduced overhead.

---

## Shared Query and Counter Snapshots

Implements R-HARN-TRACE-14.1–14.5, extending [shared acquisition](#shared-observation-acquisition).
This increment covers query backend/receipt ledgers, the complete existing
`perf::CounterSnapshot` and compatibility-append `Snapshot`. The frame subset
does not contain all process perf counters or histograms.

### Ownership and flow

Existing observers own acquisition, gates, sampling, synchronization and legacy
reporting. SDK-independent value projections feed bounded native records;
deferred export and normalization feed Perfetto and observations.sqlite.
The receipt observer belongs to the unix provider despite its `src/d3d9/`
location. No new PE transport or renderer/query policy is introduced.

| Source | Acquired input | Projection cadence | Semantics |
|---|---|---|---|
| query-backend | Locked totals | First call, existing periodic/final reports | Cumulative census and valid sampled elapsed sums/maxima |
| query-receipt | Locked totals | First call, existing periodic/final reports | Cumulative route/kind/result census and sampled result/phase totals |
| perf-frame | Existing previous/current CounterSnapshot | Opt-in frame report | Nonnegative deltas; latest GPU identity fields remain latest |
| compat-append | Existing Snapshot result | Explicit snapshot consumers and enabled frame reports | Cumulative phase calls/elapsed totals; mode 1/2 preserved |

Query periodic reports retain their existing cap. A trace starting after the
first call may contain no snapshot before the next periodic report. Final
reports after trace closure reach only the legacy consumer. Append acquisition
remains opt-in; frame reports pull an append snapshot only when enabled. No
per-poll or per-append trace events are introduced.

### Record contract

Stable numeric fields resolve source/name/unit/aggregation during cold export.
Sample and invalid-clock populations accompany elapsed totals; zero alone does
not prove measured zero. Relaxed multi-counter snapshots are not atomic
transactions. Regressing frame counters clamp to zero like the compatibility
report and retain a regression census. Latest resource/PSO IDs must preserve
exact unsigned values without signed-counter truncation.

Each projection captures one generation, native timestamp and source-local
ordinal reused by all fields. A bounded batch stages all fields and admits them
under one writer lease; closure, filtering or capacity failure cannot retain a
partial snapshot. Numeric overflow records generation-qualified loss and drops
the snapshot. Failure never changes input/legacy aggregates. Query uses wait;
frame/append use encode. Overview does not enable diagnostic acquisition.

Native and normalized metadata include acquisition_version, observation_source,
observation_record, observation_timestamp_kind=snapshot-observed, observer mode,
timing stride and field aggregation. Ordinals identify projections, not log rows.
Existing immutable SQL export retains source hashes, attempt and test provenance.

### Verification

Deterministic ledger/snapshot fixtures cover modes, invalid populations,
counter regression, exact identity and source parity. SDK-off/on tests exercise
production projection sites, stale generations, filtering and bounded exhaustion.
Pinned Trace Processor compares values and annotations against normalized input;
SQLite checks preserve metadata and test provenance. Live Wine overhead is a
separate evidence gate.

---

## Shared Diagnostic Consumers

Implements R-HARN-TRACE-15.1–15.6 and extends
[shared snapshots](#shared-query-and-counter-snapshots). Acquisition belongs to the existing
observer. The trace consumer never repeats polling, sampling, memory queries,
percentile calculations or DAG construction.

| Family | Shared boundary | Meaning |
|---|---|---|
| Query timeline/split/core/drain/poll | Acquired diagnostic report | Report observation; original IDs and populations retained |
| Process perf counters | Existing table iteration and breakdown rows | Exact integer values before display conversion; percentile window retained |
| Process memory | Existing successful/failed OS sample | Sample result; no new map walk |
| CPU supply and wait | Existing endpoint/row acquisition | Original endpoint with bounded native clock bracket; full predicate/identity metadata |
| PE sampler/recorder | Existing report output | Report receipt, cumulative sampled distribution and explicit omissions |
| Queue and signposts | Existing snapshot and interval sites | Same sequence/signpost identity; no claim of external capture coverage |
| Renderer | Existing DAG and diagnostic serialization | Structural evidence and source artifact references; no second renderer traversal |

### Record ownership and representation

The SDK-independent output facade accepts owned bounded POD records. Typed
fields retain unsigned integers exactly; formatted diagnostic reports retain
their original bytes and format/schema identity instead of reparsing external
log files. CPU-supply, wait and PE sample detail use binary little-endian row
records (encoding 4); bracketed endpoint records use binary encoding 5. These
schemas are expanded into named fields on the cold export path, not formatted
by the producer or spool worker. Reports exceeding one record use bounded,
ordered fragments admitted as one generation-qualified batch. Overflow or
truncation cannot become a successful complete report. Compatibility output
remains independent.

Native events expose source, source-local record ordinal, report/field schema,
original value and timestamp semantics. Cold normalization reconstructs report
fragments and materializes structured rows in observations.sqlite; unknown or
ambiguous report tokens remain text, never guessed numeric units. Large
structural metadata and opaque artifacts retain hashes and source links.
Report fields with no established aggregation retain source-defined semantics;
they are not silently treated as frame deltas or interval samples. Renderer
structural JSON/CSV reports carry their complete acquired payload under a
source report ID; the cold importer writes pointer leaves or ordered rows
directly to `structural_value.report_id` without reopening a producer file.
Opaque artifact outputs retain the artifact-ID path and explicit source-event
link.

The PE bridge copies bounded pointer-free report records through the generated
dispatch schema. It preserves guest process/thread incarnation and captures
session generation before transfer. The unix receiver validates size/version,
lengths and generation before native admission. Report delivery does not invoke
the sampler and must preserve LastError. No new per-draw bridge operation is
introduced when diagnostic acquisition is disabled.

### Clocks, lifecycle and failure

CPU/wait endpoints capture native brackets around the existing source clock
read. Native events use qualified midpoint observations with retained source
clock value and bracket uncertainty. Missing or excessive brackets cannot be
silently placed at export time. Endpoints and result-time counters remain
separate observations. Wait identity joins preserve owner/queue/sequence/query
and frame-window fields. Native slices require paired qualified endpoints;
unpaired endpoints remain explicit evidence.

Consumers share the existing trace admission gate, byte budget, generation and
drain/seal protocol. Writer admission uses one `fetch_add` probe with a paired
decrement when rejected; it does not retry under contention. Deferred
shared-diagnostic partition reservation is separate and uses a bounded
four-attempt CAS. No consumer owns production query, queue or resource lifetime.
Legacy report gates and expensive collector selection remain in force; overview
alone does not enable them. Closing trace admission never suppresses
compatibility output. Artifacts/SQLite inherit immutable attempt and test
provenance. External Instruments, Processor Trace and Xcode captures stay
separate acquisitions and require their own identity/clock qualification.

### Verification

Fixtures exercise each producer boundary, exact large integer/ID round trips,
fragment reassembly, malformed/stale PE records, bounded exhaustion, failed
clock brackets and preserved legacy output. SDK-off/on builds and pinned native
Trace Processor verify annotations and SQL. Bridge changes require x86/x64 PE
and unix build evidence. Existing lifecycle model checks remain applicable;
new output must not change rendering state or retirement authority. Native
fixtures do not establish live Wine overhead or external capture qualification.

### Native and SQL representation

Report encoding 1 carries exact bytes split into at most 64 fragments of 191
bytes. The cold exporter writes hexadecimal `diagnostic_payload` annotations
so UTF-8 split boundaries cannot corrupt JSON/protobuf consumers; a printable
`diagnostic_display` annotation serves the native viewer. Encoding 2 carries
exact unsigned values, unit/aggregation text and stable table keys. Values that
fit signed counters use separate native tracks; identities and larger unsigned
values remain exact instant annotations. Percentiles retain the sample count
from the same sorted ring observation, including empty rings.

Encoding 3 retains the legacy textual endpoint representation. Binary encoding
4 carries `cpu-supply-row-v2`, `wait-row-v2`, and PE sample/population records;
the native and SQL consumers expand their ordered unsigned fields while
preserving the original row report identity. Binary encoding 5 carries
bracketed endpoints. CPU supply projects qualified points, while wait
acquisition/body pairs produce native slices only when all three endpoints
qualify. Source clock reads are not retried to obtain more favorable brackets.
Failed brackets retain original values and explicit qualification status in
SQL; they do not fabricate time-aligned slices.

For sessions with at least 4096 slots, half of the existing event allocation is
reserved for shared diagnostic admission. A bounded CAS reservation runs under
the existing writer lease; only drained/sealed sessions can read reserved
records. This prevents a process counter table being limited to one thread's
1/256 share. Smaller sessions retain the original per-thread admission path.
Both partitions count toward the same configured byte/event limits and report
loss without changing the legacy consumer. The larger record size and changed
capacity partition require fresh overhead and retention-window qualification.

`observation_report`/`observation_field` preserve source/schema/ordinal,
fragment completeness, exact values and raw payload bytes; the report ID owns
the expanded field rows and links back to its native source event.
`structural_value` stores JSON-pointer leaves or ordered CSV rows either under
that `report_id` for acquired structural reports, or under an `artifact_id` for
opaque file outputs. `artifact_link` binds file outputs to their source event;
failed files remain explicit records. Paths are resolved at the producer. No
artifact timestamp is promoted into an execution interval.

Only reports produced while trace admission is open enter the native consumer.
Existing periodic/final cadence is preserved; a shutdown report after trace
closure still reaches the compatibility consumer. PE report timestamps denote
native receipt, with guest process/thread incarnations retained. `DXMT9_TRACE_PE`
remains the transport gate. External acquisitions require their existing
qualified provenance; shared signpost IDs alone do not establish clock equality.
