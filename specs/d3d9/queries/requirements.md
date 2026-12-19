---
type: "Spec Requirements"
title: "Query Requirements"
description: "D3D9 / Queries requirements and compatibility contracts."
tags: [specs, d3d9, queries, requirements]
---

# Query Requirements

D3D9 queries expose asynchronous GPU progress and query data through
`IDirect3DQuery9`. dxmt9 implements them on top of chunk sequence IDs and backend
query records, while preserving the Windows-visible COM and `HRESULT` contracts.

Traceability: R-CORE-8.1-R-CORE-8.3, R-CORE-11.4-R-CORE-11.5.

---

## 1. Supported Query Types

### 1.1 EVENT Query (`R-CORE-8.1`)

`D3DQUERYTYPE_EVENT` must be supported. `Issue(D3DISSUE_END)` must make the
query resolve only after the GPU has completed all commands ordered before the
END marker record.

### 1.2 OCCLUSION Query (`R-CORE-8.2`)

`D3DQUERYTYPE_OCCLUSION` must be supported when the Metal device supports
visibility result buffers. The returned sample count may be an approximation and
may be clamped to boolean visibility where the backend cannot provide an exact
count.

#### GPU result ownership (`R-CORE-8.2(a)`)

An implemented GPU visibility path must not substitute submitted primitives for
passing samples. BEGIN creates an issue-qualified result owner; reissue never
resets storage still referenced by encoded work. Overlapping query windows may
share a pass contribution but must not duplicate a draw. Active membership
changes are ordered boundaries, including empty and repeated BEGIN/END.

Each actual render pass contributes independently. Reusing an offset in a new
Metal encoder must not assume that Metal adds to a previous pass's value.
Every new encoder that attaches a partially used buffer must preserve its
earlier contributions through completion, including slots whose query has
already ended. A fused pass must honor an active scope inherited from
another chunk and count each user draw exactly once.
Results become readable only after the actual END receipt completes and all
contributions have retired successfully. Capacity/allocation/encoding failure
must fail closed, never produce synthetic visibility or a successful zero.
Clear, copy and internal helper draws must not contribute. Reset/release must
not invalidate storage still owned by submitted work.

BEGIN/END publication is not attachment death. Color, depth, stencil and
multisample contents needed by a later query must survive these boundaries,
including the unqueried predecessor published by BEGIN. Source-local suffix
exhaustion is not evidence that a later query will not read the attachment.

The initial bounded provider may retain an eager source boundary and reject
unsupported replay/parallel admission before effects. A submission hint MUST
preserve all contribution and completion gates, including when it changes
the number of command buffers.

### 1.3 Validation and Support Probes (`R-CORE-8.3`)

Query validation must follow Windows D3D9-visible behavior. Unsupported or
invalid query types must return `D3DERR_NOTAVAILABLE`, and
`CreateQuery(type, NULL)` must act as a support probe without returning an object.

Optional timestamp query types may be exposed only when the backend can provide
deterministic public data:

- `D3DQUERYTYPE_TIMESTAMP`
- `D3DQUERYTYPE_TIMESTAMPDISJOINT`
- `D3DQUERYTYPE_TIMESTAMPFREQ`

Driver-statistics query types that Metal cannot expose may return deterministic
zero-compatible data or `D3DERR_NOTAVAILABLE`, matching the Wine behavioural oracle
for the type.

---

## 2. Public Data Size and Bytes

Public data size is part of `R-CORE-8.3`. `GetDataSize()` must return the
Windows-compatible public byte size for the query type, including:

| Query type | Required public size |
|---|---:|
| `D3DQUERYTYPE_EVENT` | `sizeof(BOOL)` |
| `D3DQUERYTYPE_OCCLUSION` | `sizeof(DWORD)` |
| `D3DQUERYTYPE_TIMESTAMP` | `sizeof(UINT64)` |
| `D3DQUERYTYPE_TIMESTAMPDISJOINT` | `sizeof(BOOL)` |
| `D3DQUERYTYPE_TIMESTAMPFREQ` | `sizeof(UINT64)` |

`GetData(pData, dwSize, flags)` must not write beyond `dwSize`, must not leak
uninitialized memory, and must write deterministic Windows-compatible bytes for
pre-issue, unsupported-backend, and zero-stat cases.

---

## 3. Issue and Resolution

Command recording follows `R-CORE-11.4`. Query commands recorded into a
`CommandChunk` must be POD command records, marker records, or replay operations
with opaque backend handles. They must not contain D3D9 COM pointers,
Objective-C object pointers, unix-side C++ object pointers, or executable
payloads.

Each query END must bind to the actual chunk sequence ID that orders the END
marker. The deferred candidate may retain an unbound writer marker until
publication, but must never predict a sequence or treat unbound as an empty
prefix. Resolution requires a bound receipt and `completedSeqId >= issuedSeqId`
as well as the initializer, incarnation, epoch and failure conditions below.

Multiple queries may share an `issuedSeqId` when their END records are in the
same chunk. Resolution remains chunk-granular: if the chunk completed, every END
record ordered within it has completed.

---

## 4. `GetData`, `HRESULT`, and Flush

`R-CORE-8.1` requires `GetData(NULL, 0, flags)` for an EVENT query to return
`S_OK` only after the issuing chunk is GPU-complete. Before completion it must
return `S_FALSE`.

`R-CORE-8.3` requires `GetData()` to preserve Windows-compatible `HRESULT`
behavior:

- `S_OK` means the result bytes, if any, are valid for the requested public range.
- `S_FALSE` means the query is not yet complete.
- `D3DERR_INVALIDCALL` is used for invalid parameters where the Wine-oracle
  oracle requires it.
- `D3DERR_NOTAVAILABLE` is used when a query type or backend data path is not
  available.

Flush behavior follows `R-CORE-11.5`. If `flags & D3DGETDATA_FLUSH` is set while
a query is unresolved, the command recorder must commit any current chunk needed
to submit the query END marker to the backend. The busy-wait pattern
`while (GetData(..., D3DGETDATA_FLUSH) == S_FALSE) {}` must not deadlock because
the END marker remained in an uncommitted chunk.

Flush commits are ordering operations only. They must not make the query appear
resolved before GPU completion advances `completedSeqId` past `issuedSeqId`.

### 4.1 Published-prefix completion (`R-CORE-11.5(a)`)

The asynchronous query-fence path must bind END to an actual
published queue prefix, qualified by a queue incarnation. A core API ordinal
or a predicted future writer sequence is not a completion identity. An empty
prefix is valid only with a live queue incarnation.
Separate initializer uploads preceding END must also be submitted and complete
before success; an empty ordinary prefix must not bypass that dependency.

`GetData(FLUSH)` may request submission progress for that prefix, but must not
wait for GPU completion or advance the core completion cursor. A pending query
returns `S_FALSE`; actual completion permits `S_OK`. A terminal queue, stale
device epoch, or invalid receipt must not report successful completion. Reissue
replaces the old receipt, and later unrelated submissions must not extend it.
Progress requests must survive return from the poll and wake a parked encoder.
Their submission pressure retires at actual submission; the query's completion
obligation persists until both completion frontiers pass or the queue terminates.

This path may publish the current writer at END, retaining existing
bounded admission backpressure at Issue. Blocking readback/reset/teardown
flushes remain separate. Default promotion requires native/model binding,
Wine behavior, visible wild correctness and locality/non-regression evidence.
Query result-data implementation is not proved by a fence.

### 4.2 Initializer completion evidence (`R-CORE-11.5(b)`)

The initializer completion frontier must be the minimum of the observed event
signal and the contiguous prefix of successfully completed upload command
buffers. Signaling alone, completion of a later upload, or ordinary queue
completion must not authorize an earlier pending or failed upload.

The retained upload tracker must reject capacity exhaustion, stale publication
ordinals, missing events, counter exhaustion and allocation failure before
claiming a new receipt. Failure is terminal for query success; tracker entries
must not be overwritten to admit newer work. Fault tests must exercise every
tracker position and reuse across wrap. A hardware oracle must independently
gate an initializer-only stream, observe pending polls without Present/readback,
then verify all uploaded bytes after successful query completion.

### 4.3 Submission locality (`R-CORE-11.5(c)`)

A pending query's submission obligation and completion obligation are distinct.
An actual submitted prefix may discharge the former, never the latter. An
already submitted query prefix should not force publication of unrelated later
sources while waiting for GPU completion. Blocking resource/readback/teardown
wait targets retain their existing semantics.

Deferring END publication or coalescing ENDs across a live writer requires a
separate admitted marker-to-publication identity; a predicted future queue
sequence remains forbidden. Such a candidate must preserve ordered-control
cuts and may not claim the eager-publication evidence as proof of the new path.

### 4.4 Deferred END groups (`R-CORE-11.5(d)`)

A default-off coalescing candidate may attach multiple ENDs to one nonempty
ordinary writer. The group must own a lifetime-independent, queue/source/
generation-qualified marker. Admission must not predict a queue sequence.
Only successful publication of that exact writer may bind the marker to its
actual sequence. Existing Present, capacity, readback and ordered-control cuts
remain authoritative; coalescing must not remove or cross them.

Before binding, polling without FLUSH returns `S_FALSE`. FLUSH must
publish the owning writer and request its actual prefix. Deferred admission
requires an available publication credit at Issue; full admission uses the
eager Issue reference path and its existing progress/backpressure protocol.
No later source may bypass an unbound writer and consume that credit. FLUSH
must not wait for GPU completion. Once bound, future writers cannot extend the
receipt. Completion
may conservatively include commands after END within the same published chunk;
the END's initializer prefix and query result bytes remain fixed at Issue.

Reissue/release must not leave callbacks referring to a public Query object.
Marker allocation failure, stale ownership, publication failure, terminal
failure and device-epoch mismatch must fail closed. An empty writer uses the
already published prefix and must not create a never-publishable marker.
If binding fails after Tape publication, control state must retain that actual
published ownership before stopping. It must not revert to Writing, reclaim
published storage early or advance successful completion.
The candidate requires bounded safety/progress, production-predicate/native
binding, GPU readback, visible wild and matched performance evidence before
default promotion.

### 4.5 Split attribution (`R-CORE-11.5(e)`)

Diagnostics must distinguish END-forced publication, deferred groups, empty
prefix reuse and FLUSH-forced publication from unrelated semantic, capacity
and Present boundaries. A source-publication count is not a command-buffer
count. Any claimed CB reduction must name the separately measured submission
population. Disabled diagnostics must not add per-draw clocks or payload work.

---

### 4.6 Immutable CPU replay receipts (`R-CORE-11.5(f)`)

A narrower GetData replay drain must capture a query-specific immutable raw
admission ordinal. Every admitted Issue, including BEGIN, supersedes the prior
ordinal. Failed admission must not publish a receipt. The raw retains the query
wrapper through successful whole-raw replay completion; CPU completion must not
be inferred from END publication alone.

A poll must wait only for its captured ordinal. A newer same-query admission
must return `S_FALSE` without modifying output or extending the wait. Terminal
replay failure takes priority. After waiting, the poll must recheck admission
and copy an issue-qualified snapshot under synchronized ownership. It must not
access mutable Query or ordinary Device replay state concurrently with later
replay. The copied value retains its result owner and backend fence independently
of reissue/release. Reset epoch and failure must invalidate stale success.

CPU prefix completion authorizes only snapshot consumption, not `S_OK`.
Ordinary and initializer GPU completion and successful result contributions
remain required. Records after END inside the same raw remain in the CPU wait.
Missing identity, non-raw Issue, synchronous legacy policy and deferred writer
markers retain the global-drain compatibility path. Immutable receipt polling
is the production policy with no runtime disable selector. Bounded model/native
binding, hardware readback and visible wild evidence support this promotion;
matched performance non-regression and broader fault coverage remain separate
evidence obligations, not claims implied by promotion.

---

### 4.7 PE query submission hints (`R-CORE-11.5(g)`)

An early submission hint MAY cut the ordered recorder stream after a
successfully admitted END. It MUST preserve the serial query
generations, active scopes, result bytes and GPU completion requirements.
Only a valid pending `GetData(FLUSH)` for that issue MAY train its query.
Repeated polls count once. BEGIN, pre-issue polls, errors, non-FLUSH polls
and stale epochs cannot supply a stall. Device epoch changes clear history.

For shared-slot queries, PE MUST use adaptive EVENT and grouped
OCCLUSION submission. EVENT qualifies after at least 16 stalled issues
among the previous 32 ENDs of the same object. Adaptive EVENT MUST retain
qualification within the epoch, suspend hints after 64 consecutive issues
without a pending FLUSH and resume on the END following a new stall.
OCCLUSION qualifies when either of the object's previous two ENDs stalled.
All occlusion objects on a device share one attempt until the next
successfully published Present, including the interval before the first
Present. A Present that fills its writer counts at publication even when it
seals inside the append operation. No other cut renews the budget.

Grouped OCCLUSION hints MUST defer the optional cut until the next recorded
draw for which the most recent occlusion boundary in that writer is END.
This applies to hardware and software vertex processing, with or without
indices. An intervening BEGIN MUST pause the hint until another END. The
hint MUST expire with its writer, including discard, and MUST NOT claim
coverage while deferred. On multithreaded devices, END admission and hint
registration MUST be a single recorder operation. Polling the same issue
MUST preserve the same history and public result as a serial execution.

The budget applies only to optional work. A skipped or rejected hint MUST
leave ordinary FLUSH progress available, even without a later draw or Present.
Only actual submission coverage MAY suppress a duplicate request. Publication
failure MUST propagate through the existing recorder failure protocol. A hint
MUST NOT invent a receipt, return bytes early, block for GPU completion or
change the PE/Unix wire format. Adaptive EVENT and grouped OCCLUSION are the
only active PE scheduling policies. The runtime MUST NOT expose policy
overrides for the studied alternatives.

### 4.8 Query-scope CB composition (`R-CORE-8.2(b)`)

Consecutive scoped sources may share a bounded command-buffer chain only under
the [DirectWireEncode spec](../../backend/direct-wire-encode/spec.md).
Composition must preserve independent render passes, immutable result identity,
origin-qualified exactly-once contributions, END prefixes and FLUSH progress.
Sharing a CB must not authorize source reorder or early successful completion.

## 5. Lifetime

Query COM lifetime is independent from backend result lifetime. Releasing a query
while its END record is in flight must not free backend result storage or opaque
handles until the owning chunk has completed.

A query object may be reused after it resolves. Reissuing a query before its
previous result resolves follows D3D9 undefined behavior and is not required to
provide additional safety beyond preserving process integrity.

---

## Formal Verification Contracts (`R-VERIF-5`, `R-VERIF-14`, `F-QUERY-1`)

Relocated from `specs/verification/` per `R-VERIF-41.1` (legacy IDs preserved
unchanged).

Traceability: `src/dxmt9/metal/dxmt9_query_policy.hpp`,
`src/dxmt9/metal/dxmt9_query_replay_receipt.hpp`,
`src/d3d9/pe/d3d9_pe_query_stall.hpp`,
`formal/lean/Dxmt9Query/`,
`formal/tla/Query*.tla`,
`formal/tla/queries/PeQuerySubmissionHints.tla`,
`formal/tla/queries/PeOcclusionHistory.tla`,
`formal/tla/queries/Metal4VisibilityAccumulation.tla`,
`formal/tla/queries/SharedQueryTable.tla`.

- **R-VERIF-5.1**: The formal spec MUST prove that a query is never transitioned
  to the Resolved state before `completedSeqId >= issuedSeqId` (premature
  resolution is impossible).
- **R-VERIF-5.2**: The formal spec MUST prove that every Issued query eventually
  resolves (no permanent `S_FALSE`).
- **R-VERIF-5.3**: The formal spec MUST prove deadlock freedom for the busy-wait
  pattern `while (GetData(D3DGETDATA_FLUSH) == S_FALSE) {}`: if a query is
  Issued and a FLUSH is requested, the system eventually reaches Resolved
  without permanently blocking the Wine thread.
- **R-VERIF-14.1 (Query resolution, occlusion accumulation & stall-kick safety)**:
  For arbitrary sequences of `BEGIN`, `END`, `GetData(FLUSH)`, draws, pass
  splits, superseding issues, and device resets:
  1. A query MUST NEVER report ready (`S_OK`) before both CPU publication and
     GPU completion cover its issued sequence (`no_early_query_result`).
  2. Occlusion sample accumulation across pass splits and inherited fusions MUST
     neither drop nor double-count samples, and reset or superseding issue MUST
     invalidate prior receipts (`reset_and_supersede_invalidate_receipt`).
  3. PE flush-hint and stall-kick tracking MUST never mark an uncovered pending
     issue as covered (`flush_coverage_sound`); bounded liveness (`FlushProgress`)
     remains verified in TLA+ (`PeQuerySubmissionHints.progress.cfg`).

### D3D9 Query Public API FSM & Type Table (`F-QUERY-1`, `QueryApiSemantics`)

Traceability: `R-CORE-8.1`–`8.3`,
`formal/lean/Dxmt9Semantics/QueryApiSemantics.lean`,
`src/d3d9/wire/generated/d3d9_query_api_tables.generated.hpp`,
`src/d3d9/pe/d3d9_pe_device_com_cold_helpers.inc.hpp`,
`src/d3d9/pe/d3d9_pe_device_child_misc.cpp`,
`src/d3d9/provider/device_c_swapchain_query_stateblock.cpp`.

- **F-QUERY-1.1 (Closed Query API State-Transition Operator)**:
  The public D3D9 query lifecycle (`Signaled`, `Building`, `Issued`) MUST be
  formalized in Lean 4 as a closed total transition function
  `stepQueryApi(rawType, phase, rawFlags)` over all supported `D3DQUERYTYPE`
  values (`EVENT`, `OCCLUSION`, `TIMESTAMP`, `TIMESTAMPDISJOINT`,
  `TIMESTAMPFREQ`, `VCACHE`) and raw `D3DISSUE_BEGIN`/`D3DISSUE_END` bitmasks,
  proving exact per-type acceptance (`EVENT`/`TIMESTAMP`/`TIMESTAMPFREQ`/
  `VCACHE` reject `D3DISSUE_BEGIN`; `OCCLUSION`/`TIMESTAMPDISJOINT` accept
  both `BEGIN` and `END`; `0`/`BEGIN|END`/unknown bits fail with `InvalidCall`)
  (`query_issue_begin_restricted_to_scoped_types`,
  `buggy_issue_allowing_event_begin_refuted`,
  `query_issue_rejects_zero_combined_and_unknown_flags`,
  `query_issue_end_transitions_to_issued`).
- **F-QUERY-1.2 (`GetDataSize` Total Reflection Table)**:
  `queryDataSize(rawType)` MUST be reflected from Lean 4 as a single `constexpr`
  table shared across PE (`peQueryDataSizeForType`), Unix
  (`dxmt9c_query_get_data_size`), and native tests
  (`core_d3d9_device_validation_spec.cpp`), mapping unsupported types to `0` and
  all 6 supported types to their exact ABI byte sizes
  (`query_data_size_exact_abi_table`).
- **F-QUERY-1.3 (`GetData` Return-Code & Bounded-Copy Decision)**:
  `classifyQueryGetData(phase, pDataNull, size, requiredSize, rawFlags, gpuReady)`
  MUST prove exact `S_OK` / `S_FALSE` / `D3DERR_INVALIDCALL` outcomes and
  `copyBytes <= min(size, requiredSize)` (rejecting `pData == NULL && size > 0`
  and unknown flags while allowing the `pData == NULL && size == 0` probe and
  clamped partial-size copies per Wine conformance)
  (`query_get_data_rejects_null_with_nonzero_size_and_bad_flags`,
  `query_get_data_phase_semantics_and_copy_bounds`,
  `buggy_get_data_null_nonzero_size_returning_ok_refuted`). *Exclusions:*
  Metal counter-heap values and driver timestamps remain in GPU/Wine tests.
