---
type: "Spec"
title: "Query Spec"
description: "D3D9 / Queries spec, ownership, ordering, and evidence mapping."
tags: [specs, d3d9, queries, spec]
---

# Query Spec

D3D9 queries let the application probe GPU state asynchronously. Because dxmt9
uses a deferred command queue, query results are not available until the GPU has
processed the commands that surround the query. The implementation uses POD
query operations plus CPU-visible ordinary and initializer completion fences.
Section 3.1 describes the DirectWire shared-slot path and PE submission policy.
Section 4 describes the default Metal occlusion result provider. Sections 2
and 7 document the underlying fence contract and compatibility paths. The
Unix writer experiments below are independent of PE END scheduling.

The default-off deferred-END candidate (`R-CORE-11.5(d–e)`) retains that
completion predicate and initializer authority. A queue-local writer owns one
shared marker, independent of public Query lifetime. END stores that marker
and its own fixed initializer prefix. The marker carries admitted source and
storage generations, not a future sequence. The actual `sealAndPublish` seam
binds it once before making the source available to encode. A later writer
has a distinct marker even if physical Slot storage is reused.

Non-FLUSH polls never publish. FLUSH may publish only the marker's exact live
writer, and does not enter a full admission wait: END defers only below the
publication cap, otherwise it uses the eager Issue path. No later publication
may bypass that writer and consume its admission credit. Existing boundaries
also publish and bind the group. Marker storage is Unix/core ownership only;
PE query records and the PE/Unix ABI remain pointer-free and unchanged.
The eager path is the reference and remains default until candidate evidence
is complete. Missing gates are tracked in the query gap row.

---

## 1. Query Types in Scope

| D3DQUERYTYPE | Priority | Notes |
|---|---|---|
| D3DQUERYTYPE_EVENT | Required | GPU fence; most common synchronization primitive |
| D3DQUERYTYPE_OCCLUSION | Required | Sample count from visibility result |
| D3DQUERYTYPE_TIMESTAMP | Optional | GPU timestamp; requires Metal counter support |
| D3DQUERYTYPE_TIMESTAMPDISJOINT | Optional | Always non-disjoint on Metal when timestamps are exposed |
| D3DQUERYTYPE_TIMESTAMPFREQ | Optional | Nanoseconds per tick |
| D3DQUERYTYPE_VCACHE | Omit | Driver cache stats; deterministic zero-compatible data or unavailable |
| D3DQUERYTYPE_RESOURCEMANAGER | Omit | Memory stats; deterministic zero-compatible data or unavailable |
| D3DQUERYTYPE_VERTEXSTATS | Omit | VS invocations; not exposed by Metal |

---

## 2. Sequence ID Fence Mechanism

The command queue assigns a monotonically increasing sequence ID to each
committed `CommandChunk`. The finish thread increments a CPU-visible
`completedSeqId` counter after the GPU signals completion for each chunk.

```
CommandQueue state:
  currentSeqId:    uint64
  completedSeqId:  atomic<uint64>
```

A query requires `completedSeqId >= fence.sequence` as well as successful
initializer completion, a live queue incarnation and the current issue epoch.
An unbound deferred marker never satisfies this condition. The following
diagram describes the eager writer reference. A DirectWire END remains a
PE record until the owning chunk is published as described in section 3.1.

```mermaid
sequenceDiagram
    participant App
    participant Core as IDirect3DQuery9
    participant CQ as CommandQueue
    participant GPU

    App->>Core: Issue(D3DISSUE_END)
    Core->>CQ: publish ordinary writer and initializer uploads
    CQ-->>Core: actual queue incarnation, prefix N, initializer U

    App->>Core: GetData(FLUSH)
    Core->>CQ: request submission of N (no completion wait)
    Core-->>App: S_FALSE while pending

    CQ->>GPU: MTL4CommandBuffer.commit() (chunk N)
    GPU-->>CQ: completion signal
    CQ->>CQ: completedSeqId = N

    App->>Core: GetData(&result, size, flags)
    Core->>CQ: ordinary N and initializer U successfully complete?
    alt resolved
        Core-->>App: S_OK, result filled
    else not yet
        alt D3DGETDATA_FLUSH
            Core->>CQ: retain submission obligation for N
        end
        Core-->>App: S_FALSE
    end
```

---

## 3. D3DQUERYTYPE_EVENT

An event query is a GPU fence with a `BOOL` public result. A caller may poll
with `GetData(NULL, 0, flags)` without requesting result bytes.

DirectWire records `Issue(D3DISSUE_END)` in order with surrounding draws.
During encoding, `Device::issueDirectWireQuery` binds the actual admitted
chunk sequence. EVENT requires no Metal visibility result. Its shared slot
can advertise an END generation before the GPU has completed the work.

`GetData(NULL, 0, flags)` polls that receipt. If the query is unresolved and
`D3DGETDATA_FLUSH` is set, it requests submission of the published prefix.

```cpp
while (pQuery->GetData(NULL, 0, D3DGETDATA_FLUSH) == S_FALSE) {
  /* spin */
}
```

The sticky submission request is the deadlock breaker for this loop. The
finish thread advances `completedSeqId` only after actual GPU completion;
initializer completion is observed independently.

### 3.1 PE submission hints (`R-CORE-11.5(g)`)

Shared-slot EVENT and OCCLUSION queries use adaptive EVENT and grouped
OCCLUSION scheduling. Each `D3D9QueryImpl` initializes its own history when it
acquires a shared slot. Submission timing can change while draw order, result
ownership, Unix encoding, completion waterlines and the wire ABI stay fixed.
There are no PE environment selectors for query scheduling.

For EVENT, qualify when at least 16 of this object's last 32 ENDs had a
pending FLUSH. Keep qualification for the epoch and hint while at least one
of the last 64 issues stalled. For OCCLUSION, qualify when either of the
object's last two ENDs stalled and the device still has its optional cut;
defer that cut in the current writer so adjacent queries can join. Other
query types and queries without a shared slot do not receive early
submission.

The newest bit of `PeQueryStallTracker` records one valid `S_FALSE` with
FLUSH, regardless of how many times the app polls. A successful BEGIN
suspends training until the next END. A new epoch clears the history and
qualification before the decision. The shared path checks the current issue,
flags, public buffer, epoch and failure state. The fallback poll trains only
a pending END with a matching wait epoch. Invalid observations leave the
history alone. A previously qualified EVENT object wakes on the END
following a new stall. No per-poll clock, allocation or environment lookup
is needed.

With `D3DCREATE_MULTITHREADED` or forced locking, the conditional recorder
guard covers each complete `Issue` and `GetData` operation. It orders the
admitted boundary, history change and group registration together. Otherwise
an earlier END could arm a group after a concurrent BEGIN had paused it.
The normal single-producer device skips the lock.

`TryHintOcclusionForChild` checks the live command ring and pending query
identity under the recorder guard. An already sealed END cannot cut an
unrelated writer. One `PeOcclusionHintBudget` belongs to the device recorder.
Reservation consumes the attempt even if the subsequent request is declined,
since the cut may already have published a chunk. The successful Present
settlement that increments `wirePresentOrdinal` alone rearms the budget. The
sealed owner's `hasPresent()` is authoritative even when a capacity cut
publishes Present inside `appendRecord`. Unrelated publication, failed
Present and a different query do not rearm the budget.

The recorder remembers the issue epoch and last occlusion boundary. For
example, after A END, B BEGIN pauses the cut through B's draw. B END resumes
it even if B did not qualify independently. Both the fast draw recorder and
the direct UP writers for software-transformed vertices call
`prepareQuerySubmissionForDrawLocked` before consuming constants or state.
When the last boundary is END, `submitDeferredOcclusionLocked` checks that the
writer is live in the same epoch, spends the budget and submits the prefix. A
fallback through both paths cannot spend the same attempt twice. A
still-active outer scope may span that cut. Settlement or discard clears the
deferred state. The recorder retains no query pointer for this hint.

Deferred submission uses the same pre-draw flush as a capacity cut and the
shared ring doorbell. The actual producer token supplies the monotone request
target. The producer token, a PE chunk publication and a Metal command-buffer
commit are distinct. Only a covered request sets `flushedForCurrentIssue_` at
END. Deferred queries leave this bit clear and can repeat the monotone request.
A skipped, deferred or rejected hint leaves `GetData(FLUSH)` able to submit
even without a later draw or Present. Recorder failure propagates to the
caller. A non-FLUSH poll does not publish the pending chunk.

A new shared result requires matching `readyGen`, device and slot epochs,
successful slot and device state, and `completedSeqId >= endSeqId`. EVENT
publishes the generation during encode. An active OCCLUSION result also waits
for visibility contributions before publishing the sample count. Pending
polls leave the output unchanged. A hint cannot bypass either gate.

[PeQuerySubmissionHints](../../../formal/tla/queries/PeQuerySubmissionHints.tla)
checks the reduced history, grouped budget and FLUSH progress. The
`dxmt9-pe-query-stall-prop-spec` test binds these decisions to the production
history and group state. Set `DXMT9_TEST_QUERY_SUBMISSION=1` on the public
Wine query and occlusion fixtures to exercise the active policy. Value `2`
creates a multithreaded device and adds a second EVENT reader and a
cross-thread occlusion BEGIN. Value `3` makes the visibility fixture trigger
grouped submissions with software-transformed draws, one indexed and one
unindexed. The EVENT fixture checks dormancy, reactivation and a trained
object across Reset. A separate first OCCLUSION BEGIN on a fresh device
must preserve the preceding half-screen depth across a possible visibility
split. A later full depth clear follows the queried draw. Check 128 visible
samples and every red and blue pixel before training the other objects.
A second object spans three passes with sRGB writes toggled twice. Its
full and half-width draws contribute 256 and 128 samples. The final
hidden draw contributes zero. Check 384 samples and a green left half
with a blue right half.
The [public regression](../../../docs/performance/baselines/baselines-pass-planning-20261216.md#physical-query-boundaries)
records the provider control. The visibility fixture checks two objects sharing one
budget, expiry after two clean issues, adjacent queries, a cut inside an outer
query and FLUSH with no later draw. With `DXMT9_PE_CHUNK_MAX_RECORDS=16` it
also fills the writer with 15 clears and a Present before the next hint.
Both fixtures check non-FLUSH completion of predicted cuts, ordinary FLUSH
fallback, sentinel bytes and pixel readback.
The [CoP Day comparison](../../../docs/performance/baselines/baselines-cop-query-submission-20261215.md)
records the trade-off between whole-scene frame times and later isolated
queries. [Qualification gaps](../gap.md) cover remaining workload and fault
evidence.

---

## 4. D3DQUERYTYPE_OCCLUSION

An occlusion query counts the number of samples that pass the depth-stencil test
between `BEGIN` and `END`.

`DXMT9_METAL_OCCLUSION` defaults to `1`. DirectWire uses Metal 4 visibility
result buffers (`MTLVisibilityResultModeCounting`) and a shared query table
for local PE completion checks.

The PE QueryIssue record carries the opaque query handle and flags. At
encode, `Device::issueDirectWireQuery` builds an immutable active scope of up
to 64 queries, retaining other non-abandoned results. BEGIN creates a new
generation even when it supersedes a previous BEGIN. END removes that
query's membership and binds the actual chunk sequence. Submitted work
retains its original generation across reissue and release. A cut at an
inner END preserves the outer query's membership on both sides.

`MetalDirectBackendOps::tryEmitInPassQueryIssue` can change the active scope
within a render pass that has an eligible visibility buffer and free slots.
It disables the previous counting interval and defers arming the next one
until a user draw. If this path is unavailable the encoder closes the pass.
A PE cut may cause additional passes or command buffers. The result includes
each contributing interval exactly once in either case. Color, depth, stencil
and multisample contents required by later work survive the boundary.

Both the ordinary and fused Metal 4 descriptors use
`preparePassVisibility`. An active scope always needs a visibility
buffer. An ordinary pass can also reserve one for a possible in-pass
BEGIN. A fused chain contains no local issue and can inherit a scope from
the preceding chunk. Rejected fusion leaves that scope available for
serial encoding. Only an opened encoder activates its prepared scope.

After buffer acquisition or rotation, a zero slot cursor selects
`MTLVisibilityResultTypeReset`. Any used slot in the attached buffer
requires `MTLVisibilityResultTypeAccumulate` to preserve earlier results,
even when all of their owners have ended. The cursor belongs to the
buffer, independently of current query membership. An encoder that
only clears allocates no counting interval.

Each buffer has 512 slots. An OCCLUSION issue after the last slot
forces a pass close. The next pass that needs visibility obtains a
fresh buffer, while the command buffer retains the previous one.
The completion callback reads each contribution before returning any
buffer to the pool.

Each counted interval uses a fresh zeroed eight-byte contribution. On
completion the encoder credits the retained scope. Helper work does not
contribute. The BEGIN sentinel prevents publication while the query remains
active, and the shared slot token protects reissue. Public reads clamp the
64-bit result to DWORD. An incomplete or failed contribution cannot authorize
a successful zero. The shared generation and GPU fence gates in section 3.1
also apply to a completely hidden draw.

[`Metal4VisibilityAccumulation`](../../../formal/tla/queries/Metal4VisibilityAccumulation.tla)
and `QueryOcclusionResults.tla` cover bounded ownership and counting.
The shared predicates in `include/dxmt9/query_occlusion.hpp` and
`dxmt9_direct_wire_query_adapter.hpp` bind these decisions to the provider.
Core lifecycle tests and [Metal oracles](../../../docs/performance/baselines/baselines-pass-planning-20261216.md#visibility-across-encoders)
check sample counts and pixels. The 515-draw rotation test verifies the
outer query across both buffers and the latest generation of the reissued
inner query. Remaining qualification gates belong to the D3D9 and
verification gap rows.

---

## 5. D3DQUERYTYPE_TIMESTAMP

GPU timestamps report the GPU clock at a point in the command stream.

When Metal counter sampling is available, `Issue(D3DISSUE_END)` appends a
timestamp sample record carrying the opaque counter sample buffer handle and
reserved sample index. Queue replay samples the active command encoder and the
frontend records `query.issuedSeqId`.

`GetData(&timestamp, sizeof(UINT64), flags)` returns `S_FALSE` until resolved.
After completion, the backend resolves the counter range when needed and returns
a nanosecond timestamp.

`D3DQUERYTYPE_TIMESTAMPFREQ` returns `1000000000`. `D3DQUERYTYPE_TIMESTAMPDISJOINT`
returns `Disjoint = FALSE` with the same frequency when the timestamp path is
enabled. If counter sampling is unavailable, timestamp query creation fails with
`D3DERR_NOTAVAILABLE`.

---

## 6. Object Lifecycle

```mermaid
stateDiagram-v2
    [*] --> Created : CreateQuery(type)
    Created --> Issued : Issue(D3DISSUE_END)
    Issued --> Pending : chunk committed to GPU
    Pending --> Resolved : completedSeqId >= issuedSeqId
    Resolved --> Created : Issue(D3DISSUE_BEGIN or END) resets query
    Created --> [*] : Release()
    Issued --> [*] : Release() while pending; backend storage retained by chunk
```

The COM object may be released while a backend record is in flight. Command chunk
retention keeps backend handles and result storage alive until GPU completion,
without depending on public COM references.

## 7. Published-prefix asynchronous completion

Read-mostly polling is a default-OFF experimental covered-Pending candidate,
not a replacement for authoritative successful completion.
See [the authority audit and model acceptance gate](#read-mostly-backend-polling).
An ordinary completion acquire alone does not authorize bypassing terminal,
initializer, identity or persistent FLUSH submission checks.

`DXMT9_ASYNC_QUERY_FENCES` controls the implementation of R-CORE-11.5(a).
It defaults ON; explicit `0` (or an empty value) selects the synchronous
diagnostic/reference path. This is a completion-policy change, not a new
Metal occlusion/timestamp result provider.
In the compatibility writer path, END first settles the draw batch, then publishes the ordinary
queue writer and obtains `{queue incarnation, published sequence}` under the
queue mutex. With no writer it captures the existing published prefix, including
zero for a genuinely empty queue. It does not invent a Query GPU command or
use the core operation counter as a queue sequence. Active Arena/direct build
transactions reject the operation rather than returning a deferred receipt.

The initializer's separate upload stream is also part of the receipt. END
flushes pending initializer uploads without waiting and captures its submitted
shared-event value under the queue mutex. Poll requires both the ordinary
completion waterline and this initializer event value. A bounded FIFO of 64
retained upload command buffers additionally proves successful upload completion;
an error, missing event, exhausted counter or full tracker fails closed rather
than dropping an unobserved upload. Ordinary queue GPU errors also invalidate
query success independently of the resource-reclamation waterline. A failed initializer
flush yields no receipt and fail-stops; absence of ordinary commands must not
hide pending uploads. The native exhaustive product table covers both axes;
`QueryPublicationFence.tla` abstracts the initializer/Metal event axis out.
`QueryInitializerFence.tla` owns the independent two-frontier product, including
signal-before-success and bounded tracker capacity. Its expected failures
remove the upload dependency, trust the event without successful completion,
and remove capacity admission. This is an abstract driver-status model, not a
proof of actual Metal bytes or driver recovery after a device fault.

The fixed `query::UploadTracker` owns retained entries, contiguous successful
completion and terminal failure. Production supplies Metal status reads to the
same reaper that native fault tests drive with deterministic statuses. Admission
fails before allocation when capacity/event/ordinal constraints cannot be met;
failed entries and their unobserved suffix are never evicted for new work.
The initializer-only GPU oracle parks an actual command queue behind a separate
event, confirms pending query polls, releases the gate, and reads every byte
only after completion. It repeats the upload while preserving the old receipt.

The core query retains this value with its issue ordinal and device-reset
epoch. There is no callback retaining or mutating the public query object:
polling reads the queue-owned completion waterline, so destruction/reissue
cannot redirect a late callback. Reset invalidates earlier issue epochs.

FLUSH on a pending receipt raises a sticky queue submission target and wakes
the encode coordinator. It does not enter `waitForSequence`, nor does it call
`completeUpTo`. The request participates in the encoder's existing ordered
progress decisions and remains active after the producer returns until the
requested prefix has actually been submitted. Repeated polls of an already
requested/submitted prefix do not repeat encode/finish CV notifications.
Readback,
reset and teardown continue to use their blocking contracts. An already
complete query does not request submission of a newer suffix.

The shared pure predicates in `include/dxmt9/query_fence.hpp` distinguish
invalid/failed/pending/complete. `submissionWorkTarget` retires submission
pressure only at an actual submitted prefix (or completed prefix), while
`classify` still requires successful completion. A submitted but pending query
must not force unrelated later sources to split. The request value remains
sticky; no completion or reclamation cursor advances with it.
Formal/native evidence must cover delayed completion,
queue-incarnation mismatch, old/new issue receipts, empty prefix, terminal
state, reset, and persistent wakeup. END publication may change batching;
performance and command-buffer locality are explicit promotion gates.

`DXMT9_QUERY_OBSERVER` is separate, bounded, default-off evidence. It reports
query kind, identity/issue, FLUSH, result, core ordinal, published fence and
queue waterlines. Legacy observations must label the absence of an authoritative
query fence; matching aggregate counters are not identity binding. Observer-off
must not construct reports, read clocks, or acquire diagnostic locks.
Elapsed poll scopes cover core `Device::getQueryData`, not PE recorder flush
or bridge replay drain. Issue events report core/replay disposition; a recorded
PE Issue may already have returned before replay encounters a failure.
Logged queue waterlines are sampled after the call;
they may advance after an `S_FALSE` decision and are not its linearization
snapshot. Event quotas reserve 128 Issue rows independently from up to 384
poll rows; omitted rows are counted. These bounded diagnostics do not claim a
complete per-query lifecycle trace for a long game run.

Its separate recent-evidence join keeps up to 128 END summaries keyed by
queue incarnation, query identity, issue ordinal and epoch. A recent-128
sequence/marker ring joins publication, actual submission and successful
completion, including stages observed before END returns. Shared sequence
evidence applies to every matching query. `DXMT9_QUERY_OBSERVER_SKIP_ENDS`
selects a later window by skipping a fixed number of END observations; skipped,
dropped and evicted counts remain explicit. Missing stages are not inferred
from S_OK. The END timestamp is core END-return observation, not API entry;
publication may precede it. Arena publication and independent initializer
stage timestamps are not covered by this observer.

### Replay-drain and Ready-residence attribution

The PE `Query::GetData` flushes its child recorder before crossing the bridge.
The Unix `dxmt9c_query_get_data` then drains the replay FIFO before entering
the core provider. `ReplayOffloadQueue::waitDrained` waits for both an empty
deque and no in-flight replay item, or terminal stop. This is a device-wide
CPU replay condition, not the query's GPU completion predicate. Later raw
chunks and records after END within its raw may be covered by that drain.

Cold diagnostics may associate core END with the currently executing raw
ordinal and snapshot queued ordinals around the unchanged drain. The END
association must be copied on the owning core/replay thread and qualified by
immutable query identity, issue ordinal and reset epoch. Before draining,
the bridge must not read mutable Query issue/fence state; it may look up
copied diagnostic evidence using only immutable object identity. Missing,
evicted, failed, reissued and inline/non-offloaded associations remain explicit.
A post-drain END association is retrospective evidence, not authority for a
prefix wait before that END has replayed.

Publication-time Ready/Encoding/frontier snapshots and preceding ordinary
encode intervals may refine Ready-residence attribution. Queue-qualified
sequence identity and exact interval intersection are required; a sampled
completion gap is not proof that GPU execution blocks the encoder. Missing
multi-source or evicted intervals must not be synthesized. These observations
must not change admission, queue predicates, wakeups, HRESULTs or completion.

### Immutable replay-prefix polling

Production implements `R-CORE-11.5(f)` independently of the diagnostic mapping,
without a runtime disable selector. Validated QueryIssue records attach a
query-specific `ReplayDrainTarget` at raw admission; BEGIN and END both replace
its latest admitted ordinal. Contiguous and segmented raw ownership use the
same attachment seam. The existing ledger commits admission only after queue
adoption and publishes replay completion only after the entire raw succeeds.

GetData captures `{retained target, admitted raw ordinal}`. The shared
`classifyReplayReceipt` reducer returns Pending, Ready, Superseded or Failed.
The wait never follows a newer ordinal; a newer Issue returns `S_FALSE` with
unchanged output. Terminal failure dominates every state. The ledger lock
serializes the final admission recheck and snapshot copy. Copy takes the query's
cold snapshot mutex in ledger-to-snapshot order. Replay publishes its snapshot,
releases that mutex, then later publishes whole-raw completion to the ledger.
Neither mutex spans a backend poll.

The provider publishes a `QueryPollSnapshot` after owner-thread Issue, tagged
with the executing raw ordinal. It freezes query identity, issue/reset epoch,
active/failure state, result value, retained result owner and backend receipt.
`Device::pollQuerySnapshot` reads that copy, atomic loss/reset/epoch controls,
and queue-owned completion state only. It never resolves or reads the live
Query. Its GPU completion and result-byte contract matches the reference;
CPU readiness alone cannot authorize success. A poll linearized before a
concurrent reissue may finish using its retained old snapshot.
The final atomic control check is the successful poll's reset/loss
linearization point. A later reset may overlap the return; a reset already
observed in progress or a changed epoch cannot yield successful bytes.

Unqualified/non-raw Issues, absent snapshots, synchronous legacy receipts and
deferred END markers use the unchanged global drain and mutable core provider.
No per-Issue heap object is allocated; the query wrapper owns a cold mutex and
snapshot, and the copied receipt retains existing owners. The PE ABI is unchanged.
The policy does not separate the suffix inside one raw. Diagnostics from
`DXMT9_QUERY_OBSERVER` covering mutable core GetData and global bridge drains
describe only fallback calls; they are not a
complete polling census. The policy never restores a global drain
merely to collect those observations.

The `QueryReplayReceipt` model and native production-reducer/ledger tests own
bounded ordering evidence. The snapshot and Metal occlusion fixtures own
independent polling and result/readback checks. Whole-game and performance
qualification remain separate evidence gates in the verification gap.

`DXMT9_QUERY_RECEIPT_OBSERVER` independently observes receipt attempts, not the
mutable fallback provider. Its OFF instantiation removes all diagnostic phase,
route and kind operations at compile time. Enabled fixed-size census includes
missing target, non-raw admission, replay failure, supersession, recheck-not-ready,
snapshot raw/eligibility/identity rejection, and handled results. Query kind is
unknown until an immutable snapshot is qualified; diagnostics must not read
mutable query state to fill gaps. Counts-only mode reads no clocks; sampled
mode records one-in-64 disjoint elapsed phase intervals. Snapshot acquisition
includes ledger and snapshot mutex work plus copying, not isolated lock wait.
Backend pending does not establish which GPU dependency is blocking or GPU
saturation. Aggregation occurs outside runtime ownership locks and after the
normal attempt. It must preserve calls, output bytes, exceptions and HRESULTs,
and may not trigger a drain, submit, retry or extra backend completion poll.

The independent `DXMT9_QUERY_BACKEND_OBSERVER` splits `pollQueryFence` queue
acquisition from progress/classification and submission-request work. The
request decision is observed where `requestQuerySubmission` already owns the
pending-completion mutex: rejected, already submitted, existing requested
prefix, or new target requiring notification. Submitted takes precedence over
existing-target only for diagnostic classification, not for execution. Request
calls outside an observed backend poll are excluded. Runtime lock ownership,
condition-variable notifications, completion reads and return values remain
unchanged. Fixed-size aggregation occurs after release of runtime mutexes;
counts-only mode reads no clocks and disabled template hooks have no work.
Sampled post-acquisition residence cannot be called continuous lock hold when
deferred-marker publication may release/reacquire that mutex. Sample maxima
are not whole-population maxima, and observer timing does not establish GPU
limitation or an FPS opportunity.

`DXMT9_QUERY_SPLIT_OBSERVER` observes ordinary source publications by reason
and completion-bearing tail command buffers handed to `QueueLifecycleController`.
Its `command_buffer` category excludes mid-chunk sub-CB commits and initializer
CBs. Compare it with the separate `sub_command_buffers` commit counter and
`command_buffers` creation counter; none alone is a complete causal split
attribution. Final group totals and the first 128 identity events have distinct
populations. The observer does not turn the candidate on.

Completion fencing alone does not prove query data. Section 4 describes the
visibility result owner. Timestamp qualification is tracked separately.

---

## Read-Mostly Backend Polling

Status: implemented experimental candidate (`DXMT9_QUERY_COVERED_PENDING=1`),
default OFF pending observer-OFF wild qualification.

The selector is additionally disabled when `DXMT9_ASYNC_QUERY_FENCES=0`, so a
signal-only initializer reference path cannot supply success certificates.

### Implemented boundary

`query::coveredPending` is the shared pure decision. A scalar, nonzero, eager
receipt may return Pending without the queue mutex only when its incarnation
matches, its ordinary prefix is at or below a durably covered prefix, ordinary GPU
completion is still below the target, and its initializer prefix is already
successfully completed. All markers, new/unvalidated prefixes, initializer-only
receipts and possible successes take the original path. Non-FLUSH calls may
reuse the same certificate but cannot create one.

Only a successful locked FLUSH poll publishes coverage, after
`requestQuerySubmission` returns (including notification for a new request).
That owner serializes coverage publication; requested/submitted reuse under
the same queue mutex cannot overtake another request's wake. Successful upload
certificates come from `queryProgressUnlocked`, never the event signal alone.
Both certificates use release/acquire and monotone prefixes. Combining two
stale-low reads cannot invent coverage or successful uploads. No mutable
initializer tracker or `stop_` bool is read by the bypass.

Every production `CommandQueue::stop_ = true` site first publishes a sticky
query terminal latch; controller poison publishes `queryCompletionFailed_`.
The reader also checks atomic arena poison and completion failure. The latch
is not cleared on thread restart, conservatively disabling the candidate for
that incarnation. Terminal overlapping the control observations may linearize
after this Pending result, just as a failure can overlap the old locked return.
Acquire is not a promise of immediate observation across threads. Device reset,
issue epoch, retained backend and output-byte gates remain in the existing
snapshot/bridge wrapper. No successful result is authorized by cached state.

The initializer tracker may discover a new unrelated upload error only when
its authoritative owner polls; this candidate does not accelerate error
discovery. It cannot bypass an unsatisfied initializer dependency. Once ordinary
completion reaches the target, the original path refreshes initializer status.

`QueryCoveredPending` separates Request, Wake, Grant, stale reads and decision;
five mutations reject early coverage/request, early coverage/wake, invented
upload success, ignored terminal and wrong incarnation. Its safety argument
composes with the existing publication progress model; it does not prove C++
cache fairness, driver error discovery, timing or FPS. Native exhaustive truth
tables call the production predicate. The gated GPU fixture tests a real poll
while another thread holds the queue mutex, one-FLUSH progress, invalid identity
and initializer prefix, terminal rejection and exact 256-byte readback.

The backend observer now counts both covered-Pending and slow-path attempts,
with explicit `covered_pending` and `slow` totals. Fast samples cover only the
return observation, not the preceding atomic predicate. Slow phase timings
retain their previous meaning; these are not full entry-to-exit timings.
The receipt census also includes attempts that do not reach backend polling.
Observer-OFF matched performance qualification remains open.

### Verification record (2026-09-19)

Base `c6baedeb` plus this implementation. Full native, x86_64 Unix (including
install-name fixup), PE64 and PE32 builds pass. Native candidate-ON focused
tests pass 7/7, reference/OFF lifecycle tests pass 8/8, and the explicit
async-OFF policy gate passes 1/1. The x86_64 candidate predicate, gated GPU
oracle and install-name audit pass 3/3. Full TLC passes in 295.05 seconds:
65 safety, 5 progress and 157 expected-failure configurations (227 total),
including the new five counterexamples. `git diff --check` passes.

Local logs: `build/meson-logs/query-covered-{final-tests,off-tests,policy-test,
x86-tests,tla}.log`. No wild run or FPS improvement is claimed. The GPU fixture
proves 64 polls complete with the submission mutex held by the other thread;
it does not prove public-wrapper wait freedom or every hardware failure mode.

### Motivation and scope

H326's sampled backend polling cost is dominated by queue mutex acquisition
(87.73%). Pending submission requests already reuse a requested/submitted prefix
99.81% of the time. This motivates bypassing the large submission mutex for
repeated observations, not deleting the persistent submission obligation.
Neither percentage is a frame-time fraction or a measured FPS opportunity.

### Pre-change authority audit

| State | Current owner/publication | Consequence |
|---|---|---|
| Ordinary completion | `drainCompletedSequence`, release-store to `completedSeqId_` | Acquire reads are conservative progress, not an all-fields success certificate. Inflight/present bookkeeping and possible settlement failure follow the store. |
| Queue identity | Non-recycled `queryQueueIdentity_`, retained backend | Compare the receipt incarnation; a sequence alone is insufficient. Exhaustion fails closed. |
| Terminal | `stop_` under queue mutex; atomic poison and completion-failure flags | Existing completion acquire cannot replace the complete terminal predicate. |
| Initializer completion | `queryProgressUnlocked` polls event AND command-buffer status, mutates upload tracker and may stop scheduling | This is not a const read and cannot simply be called without the queue lock. Event signal alone is insufficient. |
| Submission obligation | Requested/submitted prefixes under `pendingCompletionMutex_`; publication checked under queue mutex | A cache hit must prove persistent request coverage or actual submission. Publication is not coverage. |
| Device reset/reissue | Retained snapshot, issue epoch, replay ledger and final device control recheck | Backend optimization must preserve these caller-side gates and pending/error output preservation. |

### Recommended first implementation boundary

Keep successful completion and new submission requests on the existing locked
path initially. Optimize only repeated Pending observations of a bound,
identity-qualified receipt whose FLUSH obligation is already covered.

1. Require a retained backend lifetime and a bound receipt validated by the
   authoritative owner. An unbound marker, unknown incarnation or unvalidated
   prefix takes the locked path; never synthesize publication from a sequence.
2. Read a monotone ordinary completion prefix. A stale low value may conservatively
   return Pending, but it does not permit a false Complete or false Invalid.
3. For FLUSH, require an acquire-visible, same-incarnation coverage certificate
   published only after a sticky request is installed with a guaranteed wake,
   or after actual submission. Without coverage, use the current request path.
   Do not publish coverage before the wake obligation becomes durable.
4. Check an authoritative terminal publication and retain the device's existing
   reset/identity protocol. Cover every stop/poison/failure writer before adding
   the bypass. Stale completion is safe; stale terminal acceptance is not an
   excuse to weaken the existing failure contract. Define the poll linearization
   point and overlapping failure explicitly.
5. If ordinary completion reaches the receipt, take the locked path to refresh
   initializer status and classify success. Do not wait for an independently
   cached initializer prefix with no actor guaranteed to update it.
6. Leave zero-prefix/initializer-only receipts on the locked path initially.
   No busy seqlock retry, new per-poll allocation, or raw mutable result access.

This deliberately does not promise lock-free S_OK. A later successful-read path
needs owner-published successful ordinary AND initializer completion, terminal
ordering and retained result visibility, with an independent refresh/progress
actor. Several independent atomics do not automatically constitute one coherent
`query::Progress` snapshot.

### Model connection and acceptance gate

| Contract | Existing model anchor | Required extension/test before bypass |
|---|---|---|
| No invented completion | `QueryPublicationFence.NoInventedCompletion`, `CompletionSafety` | Split read/return actions; stale low reads; completion followed by terminal before return. |
| FLUSH progresses | `StickyRequest`, `SubmissionPressureSafety`, `Progress` | Covered-hit versus slow request; reject `CoverageBeforeRequest`, `CoverageBeforeWake`, and coverage derived only from publication. |
| Correct incarnation | Publication model epoch; `QueryReplayReceipt` | Reset/reissue between reads; retired backend identity and stale receipt; unchanged output on error/Pending. |
| Upload dependency | `QueryInitializerFence.CompletionSafety`, `Progress` | Reject signal-only success and a cached Pending loop without initializer refresh. |
| No lost progress | Publication model fair Submit/GPUComplete | Reader eventually observes publication or reaches authoritative refresh; hardware cache fairness must be stated, not inferred from acquire. |

Bind the branch decision to a small production-used pure reducer with exhaustive
native truth tables. Then test the real queue path with delayed submission,
terminal/reset injection, initializer failure and mixed observations. Existing
TLA models explicitly exclude C++ memory ordering: they are prerequisites, not
a proof of this new design. Add a release/acquire publication argument separately.
Run native/TLA and GPU result-byte oracles before observer-OFF wild qualification.

### Measurement limits

Queue split rows describe instrumented owners, not a waiter-to-holder join.
Nested intervals must not be summed. The existing diagnostic table takes its own
mutex while some callers still own the runtime lock; it perturbs contention and
does not include its own aggregation time in those hold samples. Device resource
creation/destruction, initializer entries and newer direct/query paths need a
coverage audit before attributing the entire queue wait population.

---

## Formal Verification Mapping (`R-VERIF-5`, `R-VERIF-14`)

| Layer | Models & Artifacts | Coverage & Exclusions |
|---|---|---|
| Unbounded Lean 4 | `Dxmt9Query/QueryLifecycle.lean` (`no_early_query_result`, `reset_and_supersede_invalidate_receipt`, `flush_coverage_sound`) | Parametric seq-ID, receipt invalidation, and stall-kick coverage safety (`dxmt9-verify-lean-formal`, `dxmt9-formal-lean-differential-spec`). |
| Bounded TLA+ / TLC | `QuerySeqId.tla`, `QueryPublicationFence.tla`, `QueryCoveredPending.tla`, `QueryReplayReceipt.tla` (+ `.progress.cfg`), `QueryInitializerFence.tla`, `QueryOcclusionResults.tla`, `Metal4VisibilityAccumulation.tla`, `SharedQueryTable.tla`, `PeQuerySubmissionHints.tla` (+ `.progress.cfg`), `PeOcclusionHistory.tla` | Concurrency, weak-fair `FlushProgress`, visibility counter accumulation across pass fusion/splits, and named negative controls (`scripts/check/verify_tla.sh`). |
| Native & Public Fixtures | `dxmt9-pe-query-stall-prop-spec`, `dxmt9-pe-query-cost-prop-spec`, `dxmt9-query-poll-snapshot-spec`, `dxmt9-query-end-marker-spec`, `tests/conformance/d3d9/d3d9_queries.cpp` | Concrete PE/Unix polling, `GetDataSize`, and Wine conformance. Driver timings and C++ memory ordering remain outside formal bounds. |
| Unbounded Lean 4 (`F-QUERY-1.1`–`1.3`) | `Dxmt9Semantics/QueryApiSemantics.lean` (8 theorems) → `src/d3d9/wire/generated/d3d9_query_api_tables.generated.hpp` (`peQueryDataSizeForType`, `dxmt9c_query_get_data_size`, `D3D9QueryImpl::{Issue,GetData}`) | Closes public D3D9 Query API FSM, `GetDataSize`, and `GetData` arg/copy bounds (`QRY_API`, 150 differential queries) on top of `R-VERIF-5` / `R-VERIF-14`. |
