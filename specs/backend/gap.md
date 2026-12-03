---
type: "Spec Gap"
title: "Backend Gap"
description: "Implementation and evidence gaps for the Metal backend."
tags: [specs, gap, backend]
---

# Backend Gap

Domain-owned implementation and evidence gap tracker. Use the [root gap index](../gap.md) for cross-domain rollup. The modern renderer path has its own [d3d9-renderer gap](../d3d9-renderer/gap.md).

## Preparation, State Caches, and Texture Feedback

The [WineMetalGL research](../../docs/research/winemetalgl.md) informs these
requirements; upstream results do not qualify dxmt9. Existing implementations
are starting points, not evidence that the expanded contracts are complete.

| Area | Status | Current evidence and remaining work | Requirements |
|---|---|---|---|
| Shader-known preparation and shared compilation | partial | Async PSO/archive infrastructure exists (`dxmt9_pipeline_cache.cpp`, `dxmt9_archive_prewarm.hpp`). Full-key early function scheduling, shared demand/prewarm job ownership, bounded admission/retry, invalidation/shutdown refinement, and cold/warm timing remain to be qualified. | R-BACK-3.18/3.19/3.22, R-BACK-4.11 |
| Metal object and encoder binding caches | partial | Existing PSO identity/publication and separate state-cache contracts remain. Complete sampler/depth/PSO equality/generation audit, recent-entry lifetime, encoder-break/external-write invalidation, refinement and paired GPU evidence are open for the expanded contract. | R-BACK-3.20–3.22 |
| Texture usage/compression policy | partial | `Pool::createTexture` consumes `convert::toFormatMetalPolicy` and counts suppressed RT format views. Complete usage/view capability tables and actual hardware compression/bandwidth evidence remain open; omitted flags alone prove no compression benefit. | R-BACK-5.13/5.16 |
| Feedback and storage transition | partial | Existing resource retention and draw/resource paths are available, but a complete root-alias/subresource classifier and content-preserving usage-expansion transaction are not qualified. Add generation/publication/retirement refinement, failure injection, depth/stencil/MSAA/format-view GPU oracles and observer-off wild evidence before promotion. | R-BACK-5.14–5.16 |

## Backend Layer

`R-BACK-15.19` aspect-qualified pending Clear fusion: **candidate model and
native fact adapter; not a runtime optimization**. H546 directly measures 65
standalone Clear calls and records necessary geometry/hazard coverage.
`dxmt9_pending_clear_fusion.hpp::classify` adds source/command identity,
subresource, geometry, single-sample, alias, conversion/discard and serial-load
guards. The native bounded refinement covers abstract independent aspect
contents, including unrequested DontCare loads. H548 adds `projectFacts`
with real Pool/Metal-resource tests, all 20 fragment/vertex texture slots,
physical extent validation and the shared serial color-load predicate.
Actual encoder caller binding, failed-open settlement, color/depth/stencil GPU readbacks, original
capture comparison, observer-thin CPU savings and live default-owner transfer
remain open. No renderer call site or runtime selector is added yet.

H549 adds a **private** actual-caller extension: seven aspect-mask GPU
load/store fixtures, four null-open ownership failures and original STALKER
serial/candidate source/query/image checks pass. This does not change the
shared runtime. H550 proves only 2/65 candidates admit; all 63 depth-only
cases reject the projection's blanket NullRt exclusion despite a real
same-extent backing texture. Backed alias versus storage-free NullRt semantics,
ordinary-policy stores, live terminal settlement and economics remain open.
See [H549/H550](../../docs/perfomance/present-pacing/present-pacing-clear-caller.549.md).

H551 closes that projection gap: texture-backed NullRt aliases participate,
storage-free surfaces reject, and all 65 captured candidates fuse. Twenty-one
attachment fixtures per arm and twelve candidate failed-open cases pass.
H552's finite 28-execution comparison preserves original oracles and saves
1.8055 ms paired-median source Encode CPU (8/8 positive; A/A maximum 0.482 ms).
This supersedes the local coverage/economy gaps above, not live terminal/query
settlement, broader store suffixes or default-live ownership/FPS transfer.
The shared runtime remains unchanged. See
[H551](../../docs/perfomance/present-pacing/present-pacing-clear-backed-null.551.md)
and [H552](../../docs/perfomance/present-pacing/present-pacing-clear-economy.552.md).

Promotion blocker: the session coordinator's `encodeWithBorrows` collapses
exceptions to a missing submission, and its ordinary loop can then call
`completeInlineSnapshot`. The direct H551 fixture bypasses this coordinator.
Before integrating the candidate, bind failed-open status through the actual
queue and test that it cannot become successful inline completion or retry
after effects. The 242-configuration TLA regression passes but does not close
this implementation boundary.

[H553](../../docs/perfomance/present-pacing/present-pacing-clear-queue-failure.553.md)
now reproduces the boundary failure in the actual coordinator: four private
candidate cases (one/two sources, ordinary/exact stores) complete and reclaim
without GPU submission while requested depth remains unchanged. Four OFF
controls submit normally. This is a passing counterexample, not safety closure.
Explicit failure disposition, prior-carrier settlement and live wake/reset
coverage remain required before candidate promotion.

[H554](../../docs/perfomance/present-pacing/present-pacing-clear-failure-relay.554.md)
privately repairs explicit failed-open propagation across the three borrowed
callbacks. Eight terminal cases and eight OFF controls pass, including prior
encoded/unsubmitted Clear work; two original-capture oracles preserve all 65
fusions and exact pixels. This closes only those finite failure populations.
Already-submitted sub-CB retention/drain, active-encoder failure, hardware
queries, live wake/reset and repair success-path cost remain unqualified.
Canonical runtime and default-live ownership/removal status are unchanged.

[H555](../../docs/perfomance/present-pacing/present-pacing-clear-submitted-failure.555.md)
shows H554 releasing session completion ownership while an earlier committed
sub-CB is held incomplete. This is a synthetic lifetime witness, not an
established game-resource UAF. The private
[H556](../../docs/perfomance/present-pacing/present-pacing-clear-failure-drain.556.md)
repair drains that prefix with an empty same-queue fence before session unwind,
without submitting the failed tail or reporting success. Model mutations,
16 coordinator cases and original-capture oracles qualify this finite boundary.
Graceful fence-allocation/GPU-loss recovery, resource-specific query cancellation,
live wake/reset and default-live CPU transfer are not established.
The deferred-terminal-suffix prefix/natural-drain calls bypass H556's local
`encodeWithBorrows` drain; common failure-boundary coverage is still required.
[H557](../../docs/perfomance/present-pacing/present-pacing-clear-net-economy.557.md)
reprices the full private candidate against H551 serial: 1.9955 ms paired
median source-5 Encode saving, 8/8 positive against 0.402 ms A/A, all 28
original oracles passing. This closes the local net-cost question for those
images, not deferred-suffix failure coverage or default-live transfer.

[H558](../../docs/perfomance/present-pacing/present-pacing-clear-failure-boundary.558.md)
closes those two deferred-entry bypasses in private images using a shared
failure-only drain. Fresh/submitted matrices (16 cases), actual deferred
prefix/suffix matrices (16 cases), and original OFF/ON captures pass. The
prefix fixture injects typed failure; the suffix uses actual fused null-open.
A frozen-source call-site audit binds both wrappers, not a new route-level
TLA+ refinement. H557 timing is not transferred to this changed image.
Live ownership/economy, reset/wake and hardware-query cancellation remain open.

[H559](../../docs/perfomance/present-pacing/present-pacing-clear-live.559.md)
closes a matched-observer live net-CPU screen for the private full candidate:
Encode savings are 1.579–2.010 ms/frame AB and 1.614–2.072 ms/frame BA against
1.189 ms A/A. All six fixed runs complete and restore shared files; 108 raw
thread intervals are independently checked. Replay/Primary improvement and
all five component Encode screens do not pass. Host activity/run-order drift,
current renderer-only Primary/other-worker coverage and common-observer
transfer prevent global default-owner, clean FPS or promotion claims.

[H564](../../docs/perfomance/present-pacing/present-pacing-owner-live.564.md)
adds a qualified current self/root episode: renderer Primary upper 17.866
ms/frame is below Replay 28.473–28.880 and Encode 29.030–29.261. Explicit PE
clock domains close the prior root-checkpoint rejection. Remaining-worker
coverage is still open: [H565](../../docs/perfomance/present-pacing/present-pacing-process-freshness.565.md)
falsifies the own-process getrusage endpoint premise, invalidating the
aggregate residual upper bound rather than certifying a global maximum.
Use qualified self-thread lifecycle/work boundaries for remaining owned
workers; no product optimization or default promotion follows from this check.

[H566](../../docs/perfomance/present-pacing/present-pacing-owned-worker-preflight.566.md)
qualifies cooperative private worker-body observations and original-input
GPU/readback OFF/ON. [H567](../../docs/perfomance/present-pacing/present-pacing-owned-worker-live.567.md)
reaches all seven scene knots but fails the predeclared game-exit gate with a
post-episode `font2` shader-create error. Its eight compile workers lack
post-window/exit endpoints. Shared staging is restored; failure attribution,
worker lifecycle coverage and common-observer/default transfer remain open.
[H570](../../docs/perfomance/present-pacing/present-pacing-shader-count-repair.570.md)
subsequently isolates the observed provider rejection to legacy pixel-shader
operand counting. The scoped scanner repair passes failing-before native and
original-capture GPU exact OFF/ON checks. Its new live episode exits 0 and
closes all 15 observed worker-body bounds, including the eight compiler
endpoints. Whole-thread/driver coverage and default-owner/timing transfer
remain open; this correctness episode does not establish a CPU maximum.

[H571](../../docs/perfomance/present-pacing/present-pacing-default-owner.571.md)
then composes a new default-policy diagnostic episode with all 15 observed
worker bodies bounded. Encode 29.390–29.727 ms/frame exceeds Replay
28.144–28.522 in the full window; renderer root upper is 17.502 and other
body maximum upper is 0.6945. Original-capture checks, live exit/restoration
and independent raw arithmetic pass. This closes same-episode observed-body
composition, not foreign dispatch/closure coverage, observer-free transfer
or current-image removable CPU. No product default promotion follows.

[H573](../../docs/perfomance/present-pacing/present-pacing-current-clear-self.573.md)
subsequently qualifies current-image local removal for the three-member H558
Clear candidate: 2.291 ms paired-median source-5 full Encode iteration saving,
8/8 positive pairs against 0.249 ms maximum A/A. Original-input oracles and
independent raw checks pass for all 28 executions, with product supply trace
OFF and only source-boundary self clocks. This closes local repricing, not
current live per-frame savings, observer-free transfer, global owner coverage
or remaining reset/wake/hardware-query safety. No default promotion follows.

[H574](../../docs/perfomance/present-pacing/present-pacing-current-clear-live.574.md)
completes twelve matched-image live episodes, clean restoration and independent
108 self/72 scene interval checks. Encode reductions 1.088–1.433 and
2.116–2.690 ms/frame fail the 2.605 ms/frame A/A screen; OFF pacing improvement
does not repeat, and only 3/6 full-window observer controls fit the declared
±3% margin. This closes execution/measurement validation, not live saving or
observer-free transfer. H573 remains local evidence; foreign dispatch/closure
coverage and the global default-owner/removable-budget goal remain open.

[H575/H576](../../docs/perfomance/present-pacing/present-pacing-clear-crossover-preflight.576.md)
add one-image serial/candidate and immutable source-policy controls: seven
original GPU/query/lifetime runs and 2,560 policy-law rows pass. All 65 fusion
opportunities are in one source and no carried frontier occurs in the fixture;
actual prefix/suffix switching remains untested. Parity must not be used to
infer CPU savings. [H578](../../docs/perfomance/present-pacing/present-pacing-clear-default-route.578.md)
corrects the route: Tape and DCE are both default-OFF. Four actual-Device
ordinary-queue controls pass two-source policy/completion/readback checks;
the forced-DCE H577 abort is preserved outside the default-path gate.
No live/default saving or global ownership closure follows from this preflight.

R-VERIF-1.5–1.8 / R-BACK-15 attachment actions: **publication-cut repair**.
H446's L64 missing geometry exposed the default depth/stencil no-touch/no-Present
fallthrough: chunk/session exhaustion was incorrectly treated as attachment
death. H447 preserves unknown live-out contents, with a failing-before/passing-after
6,250-case production-predicate refinement and ordinary-policy Metal split/serial
exact depth/stencil readback. Repaired observer-OFF L64 and limit-0 sampled
scenes restore buildings/ground. Complete normal-policy captured-frame coverage
and repaired-image performance qualification remain open; no L64 promotion.
See [H447](../../docs/perfomance/present-pacing/present-pacing-l64-depth-publication-fix.447.md).

R-BACK-12.9–12.12 / R-VERIF-1.5–1.8: direct uniform binding now includes
immutable source/segment/state-row identity in addition to fixed payload
identity. This closes hot-only RS/TSS/viewport invalidation omitted by the
payload hash. Serial and parallel child paths share the same predicate;
native bounded cases and slot-3 Metal counterexamples pass alongside fresh
L0/L3/L64 original-capture paired qualification. The table-binding route is unchanged.
Recovery after partial uniform upload followed by failed draw encoding is not
covered by the failure-before-consumption model and remains a separate safety
gap. Native/x86 focused tests and the 230-configuration TLA regression pass.
Conservative upload cost and live-workload promotion
remain open; see [H434](../../docs/perfomance/present-pacing/present-pacing-v4-pass-localization.434.md).

R-CORE-8.2(c), [source-local query ranges](query-scope-ranges.md): default-OFF
`DXMT9_QUERY_SCOPE_RANGES` now connects the bounded owner to actual compatibility
DrawRun construction, CpuReadyTape publication, END/FLUSH, immutable polling
receipts and range-aware Metal execution. Existing pass/store and origin-CB
contribution rules remain; Direct/Arena/session/reorder/parallel routes are
excluded. Focused native tests cover 4,096 membership cases, 15,625 owner
schedules and 90 DrawRun allocation failures each with dedup ON/OFF. Real Metal
reference/candidate tests cover exact samples/pixels, overlaps, capacity splits,
no-successor FLUSH, immutable receipts, reset/reissue/release and forced tile.
The final-scope-empty PSO guard regression was found and fixed by that oracle.
H412 records same-input native CPU evidence, not STALKER FPS. Composed queue /
range / callback temporal refinement, full all-family fault coverage, strict
aggregate accounting for callback-retained metadata and default promotion
remain open. H413 adds x86_64 query/planner tests and Wine STALKER OFF/ON normal
exits; the warning-free single pair is slower ON, and current-build full-scene
visual/exact and repeated performance qualification remain open. The range
draw/state routing shortcut excludes capture and controls before effects.
Existing TLA suite success is prerequisite
evidence only; it is not a new end-to-end proof.

H414's production gap is addressed by H415's narrow serialized occlusion
release: `orderedControlWriter` retains the writer only for resolved GPU
occlusion BEGIN/END, while `releaseCpuReadySessionBeforeOrderedControl` still
posts/wakes/acknowledges ClosePass for the already-published prefix. Other
queries and readback/update keep their publication/submission obligations.
`session_release_event_spec` checks 10,080 event permutations (49 complete
legal schedules), production receipt/release predicates, stale binding and
terminal/cancellation guards; this is bounded composition, not a full runtime
interleaving proof. The existing 65 safety/5 progress/157 counterexample TLA
configurations pass unchanged.

`query_serialized_range_metal_spec` covers real contiguous/segmented import,
replay offload OFF/ON, populated prior publication, unqueried prefix/suffix,
exact 1,024 samples and pixels, deterministic Pending before FLUSH, Event and
Timestamp publication cuts, serialized reissue and sequential reset. Its
activation gate is now mandatory in every range-ON matrix entry: zero new
sources before polling, one after FLUSH (reference: two before polling).
Native repeated matrix passes 24/24; query/session regression passes 28/28,
and x86_64/Rosetta regression plus install-name audit passes 29/29 after the
default build's fixup. The gap is no longer lack of a
serialized activation fixture. Full concurrent reset/callback/fault refinement,
metadata accounting and cross-workload wild/exact qualification remain open.
H416 confirms deferred END/marker activation in STALKER with six successful,
warning-free runs and a normal sampled scene. Two observer-OFF pairs in reversed
order remain approximately 9.7% slower ON, despite fewer CBs/publications.
Performance promotion fails; repeated prefix-release synchronization and global
Arena/session exclusion remain unpriced candidates. Range policy stays default
OFF; H414's old FPS does not measure this implementation. See
[H416](../../docs/perfomance/present-pacing/present-pacing-query-range-wild.416.md) and
[H415](../../docs/perfomance/present-pacing/present-pacing-query-range-retained-release.415.md).

H417's bounded release observer confirms 535 consecutive same-prefix retained
ClosePass requests in five active STALKER Presents (7.621 ms diagnostic elapsed).
It does not observe `Closed` versus `NoActivePass` and is not a reuse capability.
Same-input closed-prefix identity/epoch/action refinement, invalidation by new
encoder work, terminal/reset and raw/FIFO progress must precede any ack elision.
The OFF/ON windows have different query populations and do not price the FPS
regression. See [H417](../../docs/perfomance/present-pacing/present-pacing-session-release-cost.417.md).

H418 adds actual ClosePass outcome observation and a same-input serialized
burst oracle: retained mode requires one `Closed` followed by 33 `NoActivePass`
outcomes, exact 1,024 queried samples, zero empty-query samples and exact pixels.
The conditional closed-prefix admission value has 2,048 invalidation guard
combinations. It is not connected to production acknowledgement elision.
H419 closes prior-snapshot provenance in the candidate by combining exact FIFO
acknowledgement and issuance in one operation. Forged snapshot fields and repeat
issuance are rejected without FIFO mutation. The fake production lifecycle
fixture exercises actual close/reopen on the same carrier and rejects the old
work generation. Trusted epoch/work-generation/quiescence ownership
is now connected for qualification only by H420's queue-mutex-owned coordinator:
actual helper results issue receipts, source/finalization/submission/terminal
edges invalidate them, and publication mismatch rejects coverage. The production
loop fixture checks issuance while paused after ack and invalidation before/after
younger publication/execution. Wake elision and end-to-end temporal refinement
remain open; existing TLA results do not
prove that future integration. Range policy remains default OFF. See
[H418](../../docs/perfomance/present-pacing/present-pacing-close-outcome-oracle.418.md).
See also [H420](../../docs/perfomance/present-pacing/present-pacing-close-coordinator-owner.420.md)
for production qualification boundaries and exclusions.

H421 adds a candidate consumer transaction, not live wake elision. A depth-six
native checker enumerates 46,656 schedules of close/reuse, work, publication,
dirty mutation and terminal stop against a serial closed-pass oracle. Reuse
renews the exact FIFO receipt and raw coverage; rejection preserves fallback,
and submit/completion actions remain excluded. `makeEncodeContext` consumes
pending uniform-dirty state before the no-op helper; production synchronization
of the context-side-effect guard is supplied by H422 below. See
[H421](../../docs/perfomance/present-pacing/present-pacing-close-consumer-refinement.421.md).

H422 connects the guarded producer-side consumer inside the default-OFF range
candidate. Queue -> dirty lock ordering keeps the clean mask/six-counter test
atomic through exact FIFO/raw acknowledgement. Dirty or stale requests retain
the ordinary Encode wake. The paused-coordinator fixture requires clean local
return and dirty fallback; the GPU burst requires observable receipt reuse plus
exact query samples/pixels. `SessionReleaseReuse` distinguishes producer ack
from actual Encode/helper events. Full concurrent reset/callback composition,
cross-workload wild correctness and observer-OFF performance promotion remain
open; no default change or recovered FPS is claimed. See
[H422](../../docs/perfomance/present-pacing/present-pacing-close-reuse-integration.422.md).

H423 adds a STALKER Day sampled visual smoke and observer-OFF reversed-order
pairs on H422. All runs exit successfully, but ranges ON remains 9.66% / 8.49%
slower. Keep default OFF; whole-policy FPS does not isolate receipt reuse.
Wild reuse/fallback activation and identical-input Arena/session route-cost
isolation remain open, alongside the broader correctness obligations above.
See [H423](../../docs/perfomance/present-pacing/present-pacing-close-reuse-wild.423.md).

H424 confirms wild receipt reuse in 226/534 retained requests. Most sampled
release elapsed time belongs to nonrepeated prefixes; the five longest waits
overlap CPU-active Encode bodies with matching sequence identities. Dirty/stale
rejection attribution remains unobserved. Global Direct/Arena exclusion is
confirmed, but full captured-query CPU route isolation remains blocked by the
general-frame ordered-control grammar. Keep default OFF; next attribute the
identified Encode bodies rather than broaden ack elision. See
[H424](../../docs/perfomance/present-pacing/present-pacing-range-reuse-activation.424.md).

H425 partitions five large range-source bodies into 54.5% encodeDraw and 39.8%
enclosing DrawRun residual. This earlier window does not reproduce H424's long
release waits; sources below the 128-command observer threshold are also not
fully attributed. No runtime change or FPS improvement follows. DrawRun
preparation/pass ownership and wait-linked source selection remain open. See
[H425](../../docs/perfomance/present-pacing/present-pacing-range-encode-body.425.md).

H428 implements H427's query-preserved, perf-OFF store-proof omission. A pure
production selector preserves normal/tape-only proof evaluation and perf counters.
Both observer modes pass 192 actual prepared-output cases; segmented/offloaded
range OFF/ON GPU query/pixel oracles pass. H429's default-route observer-OFF
wild pairs give +1.668% / -1.546% against 2.484% A/A variation: no benefit is
resolved. Broader temporal visual and alias/format cross-product evidence remain
open; perf-only summary re-traversal is unchanged. See
[H428](../../docs/perfomance/present-pacing/present-pacing-query-proof-elision.428.md)
and [H429](../../docs/perfomance/present-pacing/present-pacing-query-proof-wild.429.md).

H426 adds opt-in sequential DrawRun preparation milestones without changing
rendering policy. Five large diagnostic bodies attribute 22.466 ms to pass
entry and 17.018 ms to per-draw loop residual, versus 1.429 ms command-level
binding-plan setup. Small-source, observer-OFF and long-release-linked cost
qualification remain open. No hazard/store/query boundary can be elided from
this broad bucket alone. See
[H426](../../docs/perfomance/present-pacing/present-pacing-drawrun-preparation.426.md).

R-BACK-2.15.2 fixed comparison now avoids a temporary projection with the same
hash guard and fieldwise equality. Native float-edge/collision fixtures and
18+18 identical-input CPU semantic iterations pass. This pure substitution
changes no temporal model. Fresh Compatibility/ProductionSlot GPU exact
readbacks pass twice each; STALKER Day integration passes with zero GPU errors.
Order-reversed performance qualification remains open; verify-mode timing and
the focus-delayed wild run are not FPS evidence. See
[H390](../../docs/perfomance/present-pacing/present-pacing-fixed-projection-integration.390.md)
and [H391](../../docs/perfomance/present-pacing/present-pacing-fixed-projection-validation.391.md).

Experimental [publication stamp reuse](publication-marking.md) removes exact
texture/surface repeats only within one locked Slot publication. Default OFF;
bounded native refinement, real Pool texture/alias stamp checks and a gated
repeated-clear exact GPU oracle pass on native and x86_64. Full texture/surface
retirement/race coverage and wild/performance qualification remain open.
Arena and buffer marking are not
changed; no ingress pin is removed.
After user-installed Rosetta on 2026-09-20, system x86_64 execution and Wine
startup recover; the final-image x86_64 focused set passes 7/7. Wild cost
qualification remains open, no longer blocked by errno 86. See
[H329](../../docs/perfomance/present-pacing/present-pacing-query-pending-publication.329.md)
for the partial Pending census and exact evidence boundaries.
Fresh same-image post-recovery R657–R659 all pass with sampled game captures
and zero health counters. R658→R659 marking elapsed is 0.905→0.812 ms/Present,
but publication counts differ and FPS falls 19.422→18.821 in the single pair.
The R661 OFF repeat returns marking to 0.893 ms/Present but FPS to 18.507;
identical-policy drift prevents an FPS verdict. R660 final census confirms
99.80% of Pending uses coverage; late CB/pass fragmentation and earlier stalls
remain distinct attribution gaps. This is not stable non-regression evidence. See
[H330](../../docs/perfomance/present-pacing/present-pacing-query-pending-publication.330.md).
The [H331 diagnostic](../../docs/perfomance/present-pacing/present-pacing-stalker-scope-fragmentation.331.md)
attributes the late SemanticBoundary publication population to successful
occlusion scope replacements, not extra QueryEnd or FLUSH publication.
Default-OFF [query-scope CB composition](query-scope-cb-composition.md)
(R-CORE-8.2(b)) now admits scoped FIFO sources into CPU-ready EncodeSessions
while flushing source-tail encoders and retaining query pass boundaries.
Bounded 32,768 scope/partition/failure value traces and initial native GPU
sample/readback, gated polling and receipt tests pass; actual appended scoped
sources are asserted. Same-image observer-OFF STALKER OFF/ON/OFF runs pass
with sampled scene captures and no GPU errors: 14.832 / 14.801 / 14.941 FPS.
CBs per Present decrease about 46%, but late stalls persist and performance
non-regression/default promotion remain unqualified. See
[H332](../../docs/perfomance/present-pacing/present-pacing-query-scope-cb-composition.332.md).
A
Tape-ON/scoped-join-OFF control exposed a pre-representation physical lease
overflow abort. A 31-source native counterexample reproduces it; the fix keeps
the denied source Ready and submits the owned prefix, with ordered
completion/retry tests passing on arm64/x86_64. Full TLA rerun passes. A separate
pressure test fails under concurrent TLC load and passes isolated repeats;
that scheduling-sensitive test gap remains explicit.
H331 ran with zero session starts/appends: comparisons must
separate enabling the session coordinator from enabling scoped CB composition.
Diagnostic counters do not authorize removing membership boundaries or pins.
The [H333 follow-up](../../docs/perfomance/present-pacing/present-pacing-stalker-pre-split-wait-owner.333.md)
reproduces app-thread CPU growth before heavy scope splitting, but periodic
query reports exhaust their budget before the target window. Exclusive
pre-split replay/queue/game/Wine wait ownership remains unproven.
The default-OFF [identity-qualified wait trace](identity-qualified-wait-trace.md)
(R-BACK-WAIT-1) records every hooked receipt/resource CV entry in a bounded
Present window, separating mutex acquisition from wait/reacquisition and
retaining ledger incarnation, captured raw/query and completion frontiers.
Slow query-queue acquisition carries the actual/requested queue and END prefix.
Native checks cover ready/pending, terminal/supersession, spurious wakeups,
owner reuse, overflow, incomplete/cross-window export and overwrite refusal.
Global drains, queue-space holder attribution and game/Wine wait stacks are
not covered; frontier settlement is not the identity of an OS notification.
R671 ends at 2,080 encoded Presents before the selected 2,100 boundary and its
capture shows the desktop/Orca fallback, not the game. The analyzer correctly
rejects the unclosed CSV. Final-image R672 captures the game and closes
1400–1800 with zero overflow/incomplete/unknown rows; receipt CV/reacquisition
totals 2.817ms and recorded query-queue acquisition totals 1.723ms. Its later
slowdown is outside that window, and the CPU helper fails before sampling.
R673 closes 1800–2600 with 194 CV entries and no lost/unknown rows; receipt
CV/reacquisition totals 1.931s, 94.1% for query 54. Early-started app CPU
envelopes validate and show CPU/frame rising before large CB fragmentation.
Replay-worker and exclusive residual wait ownership remain open; see
[H334](../../docs/perfomance/present-pacing/present-pacing-identity-wait-trace.334.md).
The companion supply trace now binds ledger/raw identities and brackets
writer-slot/inflight-cap waits without changing predicates. R674 joins all
51 targets and identifies inflight-cap backpressure at count 31 inside the
query 54 replay span. R675 qualifies pre-split import CPU and guest-PC
locations, not an exclusive game/Wine/PE/Unix partition. Why publication
fragments, downstream completion progress and remaining synchronous CPU
families remain open; see
[H335](../../docs/perfomance/present-pacing/present-pacing-stalker-replay-ownership.335.md).
R676 additionally qualifies actual reason/command counts, query/scope events
and ordinary encode/submit/completion/retirement timestamps. Its 55 sources
are one populated prelude plus 54 scope closures; the cap clears on the large
head's retirement after encode and completion observation. Scope-preserving
source coalescing, exact GPU timestamps and whole-tail generalization remain
unproven; see
[H336](../../docs/perfomance/present-pacing/present-pacing-stalker-publication-progress.336.md).
The follow-up code audit confirms that scope-only publication removal would
still publish at END, while the encoder currently stores one scope per source.
Multi-scope source ownership and deferred-END receipt composition need a joint
refinement before changing this boundary. The measured encode CPU includes
prefetch/backend processing and borrow/relock work; sequence-qualified phase
attribution is still missing. Offline analysis now exposes validated native
encode CPU per complete source without changing runtime policy. The ordinary
Slot callback now brackets prefetch and backend processing in the bounded
supply trace; the analyzer retains preparation/context/return-relock residuals
as disjoint wall/native-CPU intervals. Missing phase endpoints remain
unqualified (including old traces, Arena and session/lookahead paths).
R677 qualifies all 3125 complete sources and the target's 55 publications:
the blocking head spends 13.965/14.890ms native CPU inside backend processing,
0.892ms in prefetch and 0.033ms elsewhere. Backend planning versus actual
encoding and observer-OFF cost remain open; see
[H337](../../docs/perfomance/present-pacing/present-pacing-stalker-encode-phases.337.md).
The follow-up observer binds FrameGraphBackend encodeChunk call endpoints to
the enclosing ordinary source via backend interface identity, sequence and
TID. Its analysis splits planning/setup, encodeChunk and cleanup/return and
distinguishes bypass, activated replay plan and natural-order paths. Missing
bindings/endpoints stay unqualified. R678 qualifies all 4337 complete sources
and all 55 target publications. The blocking head has 0.337ms planning/setup,
13.407ms encodeChunk and 0.005ms cleanup native CPU: encodeChunk owns 97.51%
of backend CPU in that source. Its internal owners and observer-OFF performance
remain open; see
[H338](../../docs/perfomance/present-pacing/present-pacing-stalker-framegraph-phases.338.md).
The next observer adds a pool-qualified encodeChunk command-body pair and
partitions setup/partition, command execution and finalize/return. Missing or
invalid bindings remain unqualified. R679 qualifies all 2690 complete sources
and all 55 target publications. The blocking head has 0.076ms setup/partition,
16.719ms command body and 0.162ms finalize/return native CPU. Command body
owns 98.60% of encodeChunk CPU but includes pass management and in-loop
splits, not just draws. Draw/non-draw/dispatch ownership remains open; see
[H339](../../docs/perfomance/present-pacing/present-pacing-stalker-chunk-phases.339.md).
Default-OFF large-serial-source command splitting now separates DrawRun,
non-draw, split policy and dispatch residual with disjoint endpoint/count
validation. Same-image R680 OFF/R681 ON pass. R681 qualifies 81 large sources;
its selected head has 18.545ms DrawRun, zero non-draw calls, 0.281ms split
and 0.934ms residual CPU. DrawRun includes internal pass work. Population drift
and high-frequency clock overhead prevent pure-product/FPS attribution;
DrawRun preparation/pass versus encodeDraw remains open. See
[H340](../../docs/perfomance/present-pacing/present-pacing-stalker-command-phases.340.md).

Default-OFF nested encodeDraw splitting now validates parent DrawRun, identity,
thread and clock nesting. Same-image R682 OFF/R683 ON pass; R683's largest
complete source has 27.178ms encodeDraw and 10.622ms preparation/pass/post-draw
residual CPU. Both windows have zero blocking CV entries: explicit source-only
analysis is not reproduction of the query-54 blocking head. Scene-aligned
late-hitch attribution, lower-interference binding/uniform/driver attribution
and pure product/FPS evidence remain open. See
[H341](../../docs/perfomance/present-pacing/present-pacing-stalker-draw-phases.341.md).

H344 adds bounded IdentitySerial-only structural candidate observation using
the pure producer and separate non-executable scratch. R691 joins 1470 complete
sources: 1126 query-scoped sources have zero structural successes; 20 unscoped
sources contain 40 passes/24975 candidate draws. Their inclusive source CPU is
233.533ms of 885.916ms, an upper bound including noncandidate work and observer
cost, not speedup. Incomplete resource sets and child imbalance remain key
admission questions; per-pass costs and executor economics/binding qualification
remain open. See
[H344](../../docs/perfomance/present-pacing/present-pacing-stalker-parallel-observer.344.md).

Resource-closure attribution now retains that coarse rejection and adds
pass-deduplicated raw-read/raw-write/pass-read-union detail reasons. Native
counterexamples distinguish per-draw overflow from pass-union overflow without
changing admission or capacity. Fresh R693 attributes 61/61 resource-set
rejections to pass-read-union overflow (raw-read/write failures zero), across
41 sources. Pass-specific bounded read storage and independent wide certificate
re-resolution are now implemented; wide GPU qualification and performance
remain open (see [encode scheduling gap](encode-scheduling/gap.md)). Historical
coarse traces cannot recover details.
See [H345](../../docs/perfomance/present-pacing/present-pacing-stalker-resource-closure.345.md).

R-BACK-2.15.5 known-setter nonconstant invalidation is the unconditional
implementation; the 2026-09-17 consolidation removes its runtime opt-out.
The GT2 dependency probe found identical fixed values in every comparable
batch full rebuild (421/422 per iteration), not workload-independent reuse
authority. Shared-predicate refinement explores 262,144 length-six traces
with two omission counterexamples; 4,096 fresh-value cells and native/x86
actual setter/cache/hot-hash pins pass. Same-image CPU semantics and GPU exact
pixels pass; full builds fall 422→1 and bounded CPU medians fall 2.76–3.97%
in opposite orders. See the [dependency-reuse evidence](../../docs/perfomance/mini-replay-bisection/uniform-dependency-reuse.15.md).
The [pixel/wild qualification](../../docs/perfomance/mini-replay-bisection/uniform-invalidation-qualification.16.md)
adds 30 exact OFF/ON FFP/programmed/FFP clip, mask and StateBlock frames on
arm64/x86_64, with changed-cache execution counters. Eight same-image
asynchronous GT1/GT2 wild runs complete with clean error counters and sampled
visual checks. FPS means change −0.08%/−0.57%; GT2 OFF repeats drift 4.2%, so
wild performance non-regression is not established. Global observer-off
service/FPS and broader workloads remain open. Structural acceptance does not
reclassify these measurements as proven FPS non-regression. The conservative
pixel/reference comparison remains in the fixture without a production selector.

R-BACK-2.15.4 uniform-hash observer separation is implemented. Process-isolated
native mode/counter tests and fresh same-image GT2 CPU/GPU exact evidence pass;
the [dependency/observer audit](../../docs/perfomance/mini-replay-bisection/uniform-dependencies-observer.14.md)
attributes 0.467–0.481ms of the ~1.7ms parent to nested observation. The remaining
~1.217ms includes dependency work and surviving observation, not a proven
optimization budget. The known RenderState subset is refined above; finer
per-component generations, global
observer-off service and wild/FPS evidence remain open. Default observation
and all generation/layout/lifetime authority are unchanged.

R-BACK-2.15.3 snapshot-local value simplification is implemented: fitting
ordered flat tables bypass priority/dedup work, and scalar WORLD0 matrices
reuse same-call blend slot zero. Native bounded/reference and matrix tests,
production-cache regressions, existing TLC and fresh GT2 exact CPU/GPU evidence
pass. [Snapshot-local evidence](../../docs/perfomance/mini-replay-bisection/snapshot-local-dedup.13.md)
reports lower bounded CPU costs; broader workloads, observer-off service and
wild/FPS non-regression remain open. No temporal cache authority is expanded.

R-BACK-2.15.2 fixed-uniform projection reuse is implemented at synchronous
Direct append, with unchanged content interning and Slot ownership. Bounded
native equivalence, production-cache binding, existing TLC regressions and
fresh GT2 exact CPU/GPU readbacks pass; see the
[projection evidence](../../docs/perfomance/mini-replay-bisection/fixed-uniform-projection.12.md).
This closes the duplicate value extraction, not persistent component reuse,
observer-off CPU benefit, arbitrary workloads or wild/FPS non-regression.

R-BACK-4.10 has a shared explicit MSL2.4/fast runtime compile profile and
invariant generated vertex-position outputs. Native/x86 pixel and source
contracts pass; all ten retained GT2 originals reproduce exact source/output
bytes twice on the normal provider. This repairs the bounded final-pixel
cohort, not every intermediate or workload. The fresh combined CPU/GPU
exact-policy transaction publishes successfully (r593) and passes independent
post-publication reauthentication (r598). Fresh native 14/14, x86 2/2,
expanded regression 28/28 and all 190 TLA configurations pass. Interrupted
r588 is preserved; a separate headroom admission candidate remains rejected.
See the
[position-invariance evidence](../../docs/perfomance/mini-replay-bisection/gpu-position-invariance.04.md)
and [experiment gap](../experiments/gap.md).

The unconditional lock-scope implementation is governed by
[bounded lock-scope refinement](lock-scope-refinement.md). Range-upload queue
lock elision, exact captured-backing stamp batches and immutable replay
preparation are implemented and native-verified; see
[H308](../../docs/perfomance/present-pacing/present-pacing-lock-scope-refinement.308.md).
Actual range bytes, retained input/final-Slot parity, stale Pool generations,
live snapshot capacity and three-scalar-to-one-batch acquisitions are pinned.
Full TLC passes, including the new bounded model and four negative controls;
this does not close arbitrary MT or composed generation-reclaim behavior.
[H309](../../docs/perfomance/present-pacing/present-pacing-lock-scope-wild.309.md)
adds both PE cross-builds, the x86_64 provider, six runtime specs/audits and
05/06 GT2 OFF/ON repeats. Four PE32/PE64 OFF/ON dynamic-VB DISCARD/NOOVERWRITE/
DISCARD processes pass twelve exact readback samples in an experiment fixture.
Range queue acquisitions disappear and non-app arena
update acquisitions fall, but both 06 perf pairs are slower amid large repeat
drift. That historical gate did not establish CPU/latency/FPS non-regression.
Full-upload/managed
rotation and actual final-slot reserve/append retain their existing locks.
Broader rendered/concurrent correctness and lock-tail qualification remain open.
[H310](../../docs/perfomance/present-pacing/present-pacing-payload-count-batch-cost.310.md)
removes the post-capture recount with a checked source-local snapshot byte
delta. Native/runtime mixed-role tests and 2,048 bounded arithmetic cells
pass. [H311](../../docs/perfomance/present-pacing/present-pacing-lock-scope-attribution.311.md)
reruns both the exact historical H309 provider and H310 at about 18 FPS in
06 GT2; the earlier large decline is not reproduced or independently
attributable to the lock candidate. Actual batch distribution, contended tails,
broader correctness and stable cross-workload non-regression remain open;
the 2026-09-17 structural consolidation makes the bounded implementation
unconditional and removes the opt-out rather than claiming those gaps closed.
Reference max-stamp and final-Slot comparisons remain tests. The published
completion/reclaim protocol and full-upload locking are unchanged.

[H318](../../docs/perfomance/present-pacing/present-pacing-policy-consolidation.318.md)
records the integrated consolidation: all four builds, 29 focused native checks,
six API-validation checks, ten x86_64 runtime checks and the full 210-config TLA
inventory pass. The uniform GPU oracle retains conservative rebuild comparison
and proves retired selector values are inert. No new Wine/wild FPS qualification
or broader MT claim follows from this regression gate.

[H275](../../docs/perfomance/present-pacing/present-pacing-pe-cached-com-lifetime.275.md)
closes the bounded PE Present/backbuffer cache cycle: capture-OFF controls
confirm it was not capture-specific. Private allocation credits, parent-hold
transitions and guarded borrowed aliases pass local native/ASan refinement,
12 PE lifecycle processes and four PE32/PE64 OFF/ON captures with exact fresh
source/output oracles and final Release zero. Exhaustive COM concurrency,
broader Reset/family coverage and CPU/FPS neutrality remain separate gates.

[H274](../../docs/perfomance/present-pacing/present-pacing-inline-consumers.274.md)
corrects the R-BACK-2.52 ProcessVertices live-shadow consumer contract and
fixes capture-origin traversal of canonically valid inline constant sections.
Native descriptor/identity and malformed-input pins pass. Four PE32/PE64
OFF/ON capture bundles pass exact fresh-provider source/output oracles, but
all four PE processes still fail teardown with two device refs from the
known swapchain/backbuffer wrapper cycle. H275 above supplies the later scoped
lifetime fix; H274's frozen source content alone was not full capture conformance.
Eight same-image Warn GT2 runs show
a small 05 FPS signal but no material total-CPU saving or repeatable 06 gain.
Consumer/switch/failure completeness and default promotion remain open.

[H271](../../docs/perfomance/present-pacing/present-pacing-pe-transport-inline-boundaries.271.md)
extends R-BACK-2.52 with sampled SM3 VS c255/PS c223, i15/b15 and indexed-UP
coverage. A separate PE segmented empty-role defect is reproduced, fixed and
pinned before performance qualification; 12 fresh post-fix processes preserve
pixels and append counts across the tested transports/replay policies. This
does not close all layouts/consumers/capture or either default-promotion gate.

| Area | Status | Notes |
|---|---|---|
| Application-to-Replay handoff economy (`R-BACK-2.51(j)`, `R-ARCH-6.12`–`6.17`) | Partial | The ABI/thread distinction and relocation gates are specified; existing synchronous validation/import, backing capture, and lane-specific marking remain unchanged. Complete phase/population attribution and per-relocation composed safety/progress, failure, locality, and economy evidence remain open. The owning tracker is [architecture gap](../archicture/gap.md#cpu-handoff-contract). |
| Safe batch-cut policy and offline economy (`R-ARCH-6.18`–`6.21`) | Specified | Policy-independent admissibility, deterministic reference batching, and restricted optimality claims are defined. All-cut refinement/native binding and timing-qualified policy experiments remain open in the [architecture gap](../archicture/gap.md#cpu-handoff-contract); existing production cadence and runtime selectors are unchanged. |
| `BackendDevice` interface + sim backend | ✅ | sim |
| `MTLDevice` init + `MTLCommandQueue` | ✅ | metal |
| Inline const delta (`DXMT9_PE_INLINE_CONST_DELTA`, opt-in) | ⚠️ | `R-BACK-2.52` remains default-off. [H264](../../docs/perfomance/present-pacing/present-pacing-inline-constant-replay.264.md) binds 64 family masks × OFF/ON × direct/compatibility to 1,024 ordered final-Slot draws. [H265](../../docs/perfomance/present-pacing/present-pacing-inline-constant-pixels.265.md) adds eight actual PE32/PE64 builtin OFF/ON × sync/worker processes: 576 exact sampled pixels, authoritative append/staging/teardown receipts, and a production inline-VS_BOOL mutant which fails two predicted B pixels while OFF and UP controls pass. UP remains standalone; the shader domain is bounded SM3 c0/i0/b0, not all layouts or worker interleavings. [H263](../../docs/perfomance/present-pacing/present-pacing-pe-retain-fault.263.md) retains 12 actual PE fault/getter cases. [H270](../../docs/perfomance/present-pacing/present-pacing-inline-constant-boundaries.270.md) adds 16 actual PE recorded-StateBlock and full-snapshot processes: 1,152 exact samples, independent getter/append/wire-shape/teardown receipts. This covers the tested c0/i0/b0 A-B-A-A sequences, not every StateBlock type. Wider register/layout, other consumer/failure/capture/cross-source, CPU-ready and app-local coverage plus repeated matched low-observer CPU/FPS economy remain required. [H266](../../docs/perfomance/present-pacing/present-pacing-inline-constant-economy.266.md) adds current-image OFF/ON spots: FPS +1.49%/+0.88% for 05/06, partial all-thread CPU/frame +0.24%/-0.39%; fixed-order single pairs do not prove reduced CPU or promotion. The implicit-backbuffer wrapper-cycle discovery is separate and unfixed. [H258](../../docs/perfomance/present-pacing/present-pacing-inline-constant-current.258.md) shows near-elimination of standalone records, not demonstrated current CPU savings; nested phase clocks remain unsuitable as an additive product CPU budget. |
| Copy/materialization ownership ledger (`R-BACK-2.53`, `R-ARCH-7.7`–`7.10`) | ⚠️ | Owner-qualified PE/Unix rows cover semantic state, final wire, raw bridge ownership, replay carrier fields, queue final append, mutation staging, arena bytes, and GPU uploads. The mandatory all-family PE owner emits the sole production ExactFixed/segmented final wire; ordinary non-flushing PE append now builds one prepared witness that performs qualified identity dedup, destination retention-delta calculation, capacity proof, and exact role frontiers in one admission identity walk. Admission then copies the semantic values for PE ownership and walks that owned slot once to materialize canonical record/handle/payload role bytes; seal no longer revisits semantic slots or serializes each record again. Segmented transport aliases those immutable roles. Contiguous ExactFixed must still gather the three roles because its tight payload offset depends on the final record and handle counts; that bounded copy is retained and ledger-attributed. A `CapacityPre` flush intentionally reprojects against the new destination retention state. The former PE builder/seal route remains only a differential/bootstrap oracle. Prior GT2 evidence priced the former production ExactFixed row at `0.897ms/Present`; a fresh ledger is required to measure the new admission-versus-gather split. Replay compatibility draws now regain identity-qualified island batching, but broader raw ownership and necessary GPU upload copies remain. | Re-measure the promoted path, including compatibility draws per queue acquisition and the PE canonical-role/gather rows. Necessary GPU upload/raw ownership cannot be removed without source-qualified byte-identity and GPU-handoff proofs. Bounded Wine faults, supervised pixel/locality runs, and matched performance evidence remain open. |
| Command queue ring: 32 slots, `kMaxQueuedChunks=31`, Wine/encode/finish threads | ✅ | metal; present frame-latency tokens enforce frame pacing separately |
| Commit-replay offload (`DXMT9_OFFLOAD_COMMIT_REPLAY`, engine default ON since 2026-07-10 `d45af067`; explicit `0` opts out) | ✅ | Implemented 2026-07-05: raw-chunk queue + device-owned replay worker, present-ordinal pacing (`planPresentOrdinalWait`, TLA `PresentFrameLatency` ordinal variant + `PresentOrdinalWaitIsomorphism`), bridge drain fences, fail-stop with wrapper release + ordinal-wait abort. Native pins: `dxmt9-replay-offload-queue-spec`, `dxmt9-present-ordinal-boundary-spec`. Contract: `specs/backend/spec.md` §Commit-Replay Offload (`R-BACK-2.51`). Final-review hardening 2026-07-05: offload keeps the worker's per-draw `markDrawResources` (sync bulk mark covers liveness only) because the app-thread bulk mark pins `nextSeqId_` observed before the worker publishes later slots — suppressing worker marking opened a release-in-final-frame use-after-reclaim window. **First runtime proof 2026-07-06** (`docs/perfomance/present-pacing/present-pacing-commit-replay-offload.190.md`): `+10.9%` presents (1800→1996), errors 0, visuals intact (time-phase capture lesson), after two integration fixes (wow64 thread_local client-call context carried to the worker; Begin/EndScene exempted from the drain fence). **2026-07-07:** the `abortPresentOrdinalWaits`/`waitPresentOrdinalBoundary` cv/flag mechanics were extracted into the pure, directly-tested `PresentOrdinalGate` (needsWait/waitDone truth tables plus real-thread cv release tests in `dxmt9-present-ordinal-boundary-spec`), and the `R-BACK-2.51` requirement row now states the offload contract. **2026-07-10 (blocker-removal attempt):** fixed the two documented boundary-pacing blockers — `submitPresent` previously suppressed its inline seqId boundary for *every* present in the process whenever the flag was globally on (now per-present via `core::SwapDesc::pacedByPresentOrdinal` / `dxmt9::resolvePresentBoundaryAction`, R-BACK-2.51(g)), and the ordinal wait previously used raw `maxFrameLatency_` ignoring `DXMT9_CAP_FRAME_LATENCY_TO_BACKBUFFERS` (now shares `dxmt9::cappedFrameLatency`/`backBufferLatencyCap` with the inline boundary, R-BACK-2.51(h)). Both fixes are native-pinned (`dxmt9-present-ordinal-boundary-spec` truth tables) and pass `dxmt9-verify-tla`. **Blocker found while attempting the default flip, root-caused and fixed 2026-07-10**: forcing `DXMT9_OFFLOAD_COMMIT_REPLAY=1` on an otherwise-unmodified checkout reproducibly crashed `dxmt9-imported-apply-state-value-spec` (SIGABRT, `malloc: pointer being freed was not allocated`) and `dxmt9-resource-hazard-spec` (SIGTRAP) inside `applyDrawPacketStateDirect`'s render-target/surface `shared_ptr<Surface>` handling (`device_c_chunk_replay.cpp:~1614-1624`), reached via `ReplayOffloadWorker::run` → `replayRawChunk` → `replayImportedChunk`. `lldb bt all` on both crashes showed the main thread parked in `D9CDevice::~D9CDevice()`'s `waitDrained()` (`device_c_state.cpp:20`) while the worker thread was mid-`shared_ptr<Surface>::~shared_ptr()` inside that loop. **Root cause: not a production offload race.** Both specs pass raw addresses of test-local, automatic-storage-duration `D9C*` wrapper objects (e.g. `D9CSurface renderTargetWire(renderTarget);`) as wire "handles", declared in the same block as — and constructed after — `D9CDevice cDevice`. `retainWrappersForOffload()`'s addref (`device_c_chunk_replay.cpp`) only governs delete-on-zero lifetime for heap-allocated production wire wrappers; a refcount bump cannot extend a stack object's lifetime, which C++ destroys at scope exit regardless of the counter. Because `cDevice` was declared first, it was destroyed *last* — the two specs never called anything that would fence against the offload worker, so by the time `~D9CDevice()`'s drain finally ran, the wire-referenced stack locals were already gone, and the worker read/copied a `shared_ptr<Surface>` out of destroyed/reused stack memory. Every other `dxmt9c_device_*` bridge call gets this fence for free from the generated `drainDeferredReplay()` prologue (`device_c_bridge_*.cpp`); these native specs talk to `D9CDevice` directly and bypass that layer. **Fix (test-only, no production/default change):** both specs now call `dxmt9::d3d9::drainDeferredReplay(&cDevice)` immediately after each `commit_chunk`/`commitWireChunk()` (see the comment on `commitWireChunk()` in `imported_apply_state_value_spec.cpp`), and their event-count/index assertions were made offload-aware to account for the offload path's legitimately different `skipDrawResourceMarking=false` replay shape (the pre-existing, documented "Deliberately NOT didBulkMarkResources" hardening above — unchanged). Regression-pinned by `dxmt9-imported-apply-state-value-spec-offload` / `dxmt9-resource-hazard-spec-offload` (`tests/native/backend/meson.build`, same binaries with `DXMT9_OFFLOAD_COMMIT_REPLAY=1` forced); 10/10 repro-loop runs clean on both after the fix. **Engine default flipped to ON 2026-07-10 (`d45af067`, H216)** with all three blockers resolved. Pure engine-default runtime proof: `2,220` presents / zero GPU errors, `present_boundary_skipped` exactly `1.0/present` — only chunk-replay presents skip the inline boundary. **2026-08-29:** opaque-depth index reorder was decoupled and returned to explicit default-off after STALKER Day measured `97.53 ms/present` candidate CPU, `90.2%` post-build rejection, and `4.779 -> 9.939 FPS` when disabled with GPU time neutral (`11.13 -> 10.69 ms/present`). Offload remains promoted independently; index reorder awaits pre-build economy and bounded-work gates. |
| Resource-scoped direct-call replay fence (`R-BACK-2.51(d)`) | ⚠️ | Implemented locally: a device-owned ledger canonicalizes shared-wrapper aliases by core-buffer identity, uses transactional queue→ledger publication, and wakes scoped waiters on replay, clean stop, and poison. Synchronous admission captures versioned backing generations and raw-entry residency tokens; rename-ring reuse excludes both GPU-in-flight and raw-resident entries, while live-only draws avoid resolver scans and the 832-byte payload. Buffer lock/unlock remain the scoped allowlist: DISCARD bypass requires the actual runtime rename capability, NOOVERWRITE keeps its caller-owned contract, unlock requires a successful paired lock, and global/scoped terminal outcomes return before provider entry. Deterministic native coverage is in `dxmt9-replay-offload-queue-spec`, `dxmt9-dynamic-rename-ring-spec`, `dxmt9-core-device-com-spec`, `dxmt9-pe-buffer-lock-order-spec`, and the process-separated production-env-gated `dxmt9-replay-byte-identity-{off,on}-spec`. The critique-focused set is 6/6 green and the default non-GPU native+TLA/audit suite is 105/105 green (`build/meson-logs/drain-scope-critique-{focused,native}.txt`). Gate B remains locally green: the OFF/ON observers traverse the actual commit dispatcher and pass with byte-identical admitted binding bytes and ledger outcomes. The complete TLA gate is green; `ReplayScopedDrain.tla` generated 654,565 states (93,020 distinct, depth 18) with every configured safety/liveness check passing, including alias-scoped waits and raw-residency accounting (`build/meson-logs/drain-scope-critique-native.txt`). The x86_64 unix provider and both builtin PE arches compile in ABI lockstep, and the provider install-name audit passes (`build-{x86_64,win32-x64,win32-x86}-builtin`; `build-x86_64-builtin/meson-logs/drain-scope-critique-provider-audit.txt`). Wine conformance is not green: the sandbox rejects the required wineserver IPC bind; the conformance runner fails unreported tests on a non-zero Wine exit, and the lock-heavy probe records `resource_lock_error_policy=fail` plus an R-BACK-39.4 regression instead of a false skip/OK (`experiments/output/d3d9-conformance-drain-scope-blocker-failclosed/`). Promotion remains blocked on an environment-complete shader corpus/full suite, an actual two-renderer D3D9 conformance pass, paired A/B attribution, and wild visual/runtime validation. |
| Resource-scoped replay fence final interleaving hardening (`R-BACK-2.51(d)`) | ✅ | 2026-08-04 native hardening publishes device/worker failure and stops admission before failed replay completion, terminal-gates every owner-bearing drain exemption except teardown-only addref/release, and amortized-sweeps expired core-handle alias targets. `dxmt9-replay-offload-queue-spec` reaches a barrier from an injected negative replay result while the failed chunk is still in flight and pins global-drain failure, refused/unmoved enqueue, no-drain provider-entry sentinels across shader/vdecl, resource, swapchain, and query families, scene fail-stop, teardown reachability, and cache churn. `ReplayScopedDrain.tla` now separates queued, in-flight, successful completion, failure observation, terminal publication, and failed retirement; the complete model generated 1,164,757 states (151,948 distinct, depth 21) with `RawResidencyMatchesOutstanding`, `InFlightRetainsResidency`, `TerminalPrecedesCompletion`, and `FailureBlocksAdmission` green. The focused set is 7/7 and the non-GPU native+TLA/audit suite is 105/105 green. Runtime/Wine promotion gates remain those in the preceding row. |
| Ring allocators: `RingArena` for argbuf, replayStore, staging, copyTemp | ✅ | metal |
| Clear-as-load-action folding | ✅ | metal |
| Explicit partial Clear attachment preservation | ✅ bounded backend oracle | `encodeClearPassImpl` keeps nonempty rectangles out of full-attachment load Clear and uses clipped draws with exact attachment formats/sample counts. `clipClearRect` has exhaustive native region coverage; `clearColorStoreAction` preserves source samples across resolve and later Load. `dxmt9-partial-clear-spec` passes actual MRT, mip/cube isolation, overlapping MSAA Clears and independent exact depth/stencil readback on the Apple Silicon Depth32Float_Stencil8 backing. This does not claim complete viewport/API conformance, packed desktop depth24 coverage or GT2 capture fidelity. [Evidence](../../docs/perfomance/mini-replay-bisection/gpu-policy-qualification.03.md). |
| Render-target change → encoder split | ✅ | metal |
| Encoder merging with exact hazard tracking | ✅ | metal; Bloom overlap remains diagnostic only for false-positive measurement |
| PSO cache: `ShaderVariantKey`, async compile, `MTLBinaryArchive` disk cache (`R-BACK-3.1`–`3.17`) | ✅ | `ShaderVariantKey` now applies the production-called pure backend identity rules: portable FFP omits alpha-test enable/function while tile FFP retains them; general draw keys omit sampler min/mag linear filtering (stretch retains it); attached inactive blend fields fold to `Add`/`One`/`Zero` while write mask/format remain, and invalid formats fold to no-attachment. Runtime vertex-stream offsets are excluded from vertex source/PSO identity while declaration elements and strides remain; per-draw binding payloads still retain exact offsets. Draw handles use append-only release/acquire segmented blocks rather than cloning the full slot prefix. Native truth tables cover all canonicalization cases and `dxmt9-pso-slot-publication-spec` covers boundaries, generation rejection, exhaustion, and concurrent readers. Opt-in bounded diagnostics separate source tuples, composite pre-source backend identity, its VS/PS/clip/layout/FVF/depth/stencil components, vertex declaration elements and stream binding sub-axes, retained descriptor axes, and lookup/source/publication stages without adding fields to the authoritative key; observer-off performance evidence remains mandatory. HDR1 component evidence localizes the saturated pre-source fanout to stream-zero offset, while declaration and stride axes stay bounded. The identity proof is value-level only; shader ABI/pixel correctness still requires the separate GPU oracle and shader corpus. |
| DSS cache: `DepthStencilKey` + `StencilFaceKey` | ✅ | metal |
| FFP shader generator: `makeFfpVertexSource()` + `makeFfpPixelSource()` | ✅ | metal |
| Half-pixel offset in VS | ✅ | metal |
| Pixel shader texture V orientation contract | ✅ | default programmable `texld` path preserves D3D V; `DXMT_DEBUG_FORCE_PIXEL_V_FLIP` is debug-only |
| Alpha test `discard_fragment()` | ✅ | metal |
| Clip plane `[[clip_distance]]` | ✅ | metal |
| Argument buffer layout: `DrawUniforms` | ✅ | metal |
| `MTLBuffer` / `MTLTexture` allocation | ✅ | metal |
| `mapBuffer` DISCARD / NOOVERWRITE / plain | ✅ | metal |
| `NOOVERWRITE` exact byte-range publication (`R-BACK-5.12`) | ✅ | `core::Buffer` retains successful lock offset/size/flags; DEFAULT+DYNAMIC writable unlock uses `Device::uploadBufferDataRange` and `Pool::uploadBufferDataRange` with overflow-safe bounds. Native core/pool tests pin `[96,192)` publication and untouched sentinels; `NoOverwriteByteRange.tla` checks the disjoint in-flight-read/write-range invariant. The intentional full-shadow counterexample config remains an expected-failure regression guard. |
| Deferred destroy: `destroyPending` + `Pool::reclaimCompleted()` | ✅ | metal |
| Back buffer `DontCare` after present | ✅ | metal |
| Occlusion query-cut attachment preservation (`R-BACK-15.8`–`15.9`, `R-CORE-8.2(a)`) | ✅ conservative candidate guard / ⚠️ broader qualification | When the default-OFF Metal occlusion provider is enabled, `prepareRenderPassWithStoreProofLookahead` preserves concrete color/depth/stencil stores provider-wide, including an unqueried predecessor cut by BEGIN. Unknown stores are excluded and MSAA color retains storage alongside resolve. Arm64/x86_64 Metal fixtures assert preserving Store accounting across an unqueried depth writer and three queried readers. [H320](../../docs/perfomance/present-pacing/present-pacing-occlusion-timeline-stateblock.320.md) records R643's discarded-depth/missing-geometry failure and R644's mixed results/spot scene recovery. Lifecycle TLA does not prove attachment semantics. MSAA breadth, full-sequence equivalence and unconfounded performance remain open; source-local suffix exhaustion is not authority to re-enable elision across these cuts. |
| `CAMetalLayer` swap chain, `nextDrawable`, blit, vsync | ✅ | metal |
| Encode + finish threads | ✅ | metal |
| Surface ops: SurfaceCopy, StretchRect, Readback, ColorFill | ⚠️ | [H461](../../docs/perfomance/present-pacing/present-pacing-occlusion-stretch-oracle.461.md) fixes H459's zero-anisotropy sampler and the subsequent multisample-to-texture2d binding failure. Six arm64 policies pass 36 exact-green scaled stretch cases from 1x/2x/4x sources, separately from direct query-pass resolve/readback. Public PE, nonuniform/partial coverage, stale-resolve sequences and x86_64 breadth remain unqualified. |
| MSAA: multisample + resolve textures | ✅ | metal |
| Wine bridge: `WinemetalApi` (shader-only — 4 fields; window/layer removed) | ✅ | metal |
| Shader compilation thunk: `dxmt9_winemetal_compile_shader()` | ✅ | metal |
| WSI: `macdrv_get_cocoa_view` dlsym + lazy `CAMetalLayer` attach on first present | ✅ | metal; `encodePresent` lazy-creates via `dispatch_sync` to main thread; no custom Wine fork required for the DLL override path |
| `setMaxFrameLatency()` and Immediate default run-ahead policy | ✅ | `setMaxFrameLatency()` is wired to `CAMetalLayer.maximumDrawableCount`; `R-BACK-6.10` additionally resolves an untouched Immediate default to one incomplete present without changing the public maximum. The inline seqId and offload present-ordinal paths share `resolvedPresentFrameLatency()`. Native evidence: `dxmt9-present-ordinal-boundary-spec`; phase-aligned GT2 evidence: request-to-completion `274.788 -> 125.048ms`, CPU-present-to-display `307.194 -> 155.734ms`, drawable waits `146 -> 0`, throughput neutral within noise. |
| Canonical command-chunk stable-index replay boundary | ✅ | `R-BACK-2.54`–`R-BACK-2.55` use the canonical suffixless format with numeric wire version 2. Production negotiation, PE recording, unix commit, and offload replay accept only that version; the former wire-selection environment variable, forced legacy fallback, retired declarations, and retired fixture corpus are absent. Native evidence includes `dxmt9-chunk-record-{layout,registry,validation,replay,allocation}-spec`, `dxmt9-pe-chunk-record-value-spec`, `dxmt9-resource-hazard-spec`, canonical bridge marshalling/B1 microbench fixtures, and `dxmt9-verify-tla`. The historical paired Wine/GT3 artifacts remain useful as the promotion evidence baseline. |
| Broader replay allocation and GPU hazard audit | ⚠️ | Canonical command-chunk warm-path capacity reuse and replay ownership are covered by `dxmt9-chunk-record-allocation-spec`, `dxmt9-resource-hazard-spec`, offload variants, and TLA+. This closes the command-chunk portion only. A general allocation interposer, whole-runtime warm zero-system-allocation proof, and the broader barrier/hazard-ordering audit across `R-BACK-2.14`–`R-BACK-2.28` remain open; do not treat the scoped evidence as full closure of `R-BACK-2.56`. |
| Bridge op budget / hot-path batching | ⚠️ | `dxmt9-bridge-ops-spec` now pins generated bridge opcode count/range and keeps DOD chunk bridge ops distinct from legacy per-draw calls. Runtime benchmark counters by workload class are still required for R-BENCH-2.3-R-BENCH-2.5 |
| Producer concurrency: bridge synchronicity classes and thread ownership (`R-BACK-43.1`–`R-BACK-43.7`) | ⚠️ | New topic (2026-08-21): the closed synchronicity taxonomy for `dxmt9c_*` entries and the six-class thread-ownership contract, motivated by the measured ~1.0 ms/present producer mutex wait and the case-by-case safety re-derivations it forced. T2a' (arena-stamp marking with the frozen-ticket re-stamp protocol) is the first governed relaxation, backed by `ProducerMarkReclaim.tla` plus two counterexample configs. Open: classification-table audit, `record-only` de-synchronization, shared thread-affinity assert helper, T2b/T2c/T2d, and the C++ memory-order interleaving harness. Detail: [`producer-concurrency/gap.md`](producer-concurrency/gap.md). |
| Managed buffer mutation offload (`R-BACK-44.1`–`R-BACK-44.11`) | ⚠️ | The R-BACK-44.1–44.8 FIFO mutation transport is implemented, evidence-complete for its promotion matrix, and default on with explicit rollback. The default-off R-BACK-44.9 observer now records production mutation, first GPU/CPU use, typed barriers, completion, and strict reports; its earlier economic result was retracted because the ordinal domains were inconsistent. A fresh matched decision-gate run remains required, and composition is forbidden. Detail: [`buffer-mutation-offload/gap.md`](buffer-mutation-offload/gap.md). |
| Direct wire-to-Metal encode (`R-BACK-45.1`–`R-BACK-45.14`) | not started | Specified as a CPU-first `ExperimentalCandidate` (default OFF) collapsing the PE → Replay/SoA → Encode pipeline into a single-pass dirty-bitmask wire encoder on the Encode thread with built-in pending Clear fusion and O(1) active-pass hazard tracking. Formal TLA+ models, shared predicates, native/GPU oracles, runtime implementation, and wild performance gates remain open. Detail: [`direct-wire-encode/gap.md`](direct-wire-encode/gap.md). |
| Encode scheduling: immutable partitions and publication (`R-BACK-2.57`–`R-BACK-2.59`) | ⚠️ | Serial identity/explicit range consumption and complete preflight are implemented; published-storage type sealing and production explicit plans remain open. Detailed evidence and missing work: [`encode-scheduling/gap.md`](encode-scheduling/gap.md). |
| **D3DBC → MSL translation**: SM2/SM3 arithmetic, texture, flow control (IF/ELSE/ENDIF, LOOP/ENDLOOP, REP/ENDREP, CALL/RET/LABEL), transcendental (SINCOS, LOG, EXP), comparison (SGE, SLT), matrix (M4x4, M4x3, M3x4, M3x3, M3x2), MOVA; placement-invariant float-literal formatting | ✅ | metal; R-BACK-4.1, R-BACK-4.9. The formatter classifies IEEE-754 special values by bits and uses locale-independent `to_chars` for finite values. Native bit-pattern truth tables and the three `fp_special` DEF shader-corpus cases pass. A Tape-on GT2 Rosetta sample caught the former locale-backed stream path repeatedly faulting in `snprintf_l` after first-use shader generation moved onto `dxmt9-encode`; the replacement completed 1,859 frames, emitted a `.3dr`, and rendered correctly. |
| Per-frequency draw-uniform split (`R-BACK-12.1`–`R-BACK-12.21`) | ✅ | Landed: `VsConsts`/`PsConsts`/`FfpVsConsts`/`FfpPsConsts`/`DrawVolatile` host structs + MSL prelude (A2), `setVertexBytes` bridge (A1), shader translator routing (B1), backend `DirtyMask` + range counters at chunk import (C1), encoder per-stage bind + `setVertexBytes` push (C2), `uniform_*` perf counters (C3), layout + dirty unit specs (D1, D2). Measured (offscreen-heavy@256, 3 reps): `transient_upload_bytes` 87 MB → 1.17 MB (−98.7%), `uniform_build_cpu_ms` 380 → 15 (−96%), pixel-identical output, fps within noise of baseline. **Cleanup closed (2026-05-08/09):** encoder `LocalDirtyState` replaced with `uniform::DirtyState` (E1 `e0ea2e2`); legacy `DrawUniforms` host struct + `buildDrawUniforms` removed (E2 `bf2ca5e`, `86131d6`). |
| Submission grain: 1 chunk → N MTLCommandBuffer chain (`R-BACK-2.29`–`R-BACK-2.34`) | ⚠️ | **Production default is `per-render-pass + cap=4`** per R-BACK-2.34 — `dxmt9_draw_encoder.mm:267` returns `MidChunkCommitPolicy::PerRenderPass` for the no-env case, matching the spec text in `specs/backend/requirements.md`. The earlier "spec drift flagged" note in this row was itself based on a misread of `midChunkCommitPolicy()` and has been retracted; the architecture-comparison.md "Y1 default 1:1-to-4 cap=4" claim is correct. **Implementation history:** S2 (`encodeChunk` mid-chunk split via `splitMidChunk` lambda mirroring `splitBeforeBlockingPresent`, env-driven `DXMT9_MID_CHUNK_COMMIT_POLICY=off\|per-render-pass\|per-n-records`, originally default `off`). U1 (R-BACK-2.33 chain length cap via `splitMidChunkUnderCap` wrapper + `DXMT9_MID_CHUNK_COMMIT_CAP_PER_RENDER_PASS=4` default; cap=0 disables for diagnostic A/B). Y1 (R-BACK-2.34, commit `539b515`) flipped the no-env default from `off` → `per-render-pass`; `policy=off` remains reachable as the legacy 1-CB-per-chunk opt-out. S1 TLA: `CommandQueue.tla` extended with sub-CB chain (39,638 states pass). Counters `sub_command_buffers` + `chunk_subcb_count_max` in table + per-frame snapshot. **CC1 (2026-05-10):** earlier docs misclaimed dxmt9 borrowed DXMT's "submission slot chain"; verified DXMT actually uses strict 1 chunk = 1 CB. R-BACK-2.34 is a dxmt9-original divergence, more aggressive than DXMT. **BB1 SFIV +49% fps (13.25 → 19.77)** measured on synthetic SFIV fixture — this provided the chain-rich evidence U1 was missing and motivated the Y1 default flip. **S3 menu A/B (light scene):** `command_buffers / frame` 1 → 2 with `present_acquire_wait_ms` p99 **−93%**. **U1 heavy-scene A/B (RP≥10, ≈1500 frames):** `command_buffers` plateaus at 4 (cap holds), `gpu_command_buffer_time_ms` p99 **−44%** (290 → 163 ms — pipelining win measured) but fps unchanged within noise (11.89 → 11.24) because 4× tile-flush + commit overhead absorbs the gain on that profile (≈2.1 ms / frame per `docs/research/g-axis-tuning.md`); the cap from R-BACK-2.33 bounds that worst case. **Still missing:** wild-title fps measurement (BB1 SFIV is synthetic only); `per-n-records` split path implemented but not exercised by probes; R-BACK-2.32 formal evidence. |
| Encode scheduling: overlap and execution lanes (`R-BACK-2.35`–`R-BACK-2.50`, `R-BACK-2.60`–`R-BACK-2.66`) | ⚠️ | The commit-replay worker, bounded Tape/session lane, production serial planner, and source-local `MTLParallelRenderCommandEncoder` provider are implemented. Source-local child binding/order now has a green TLA+ → shared transition → native truth-table → two-child Metal pixel chain, while the bounded Render Tape parallel-join model and fresh-process identity/ExplicitParallel CLI oracle require exact observable equality and non-vacuous worker work. The completed promotion matrix rejects default promotion: the valid decisive GT2 pair was mixed (official +1.2441%, harmonic +1.7771%, median -1.3590%), repeat GT2 harmonic -3.7556% / median -2.4312%, GT1 official -1.2492%, GT3 official +2.2912%, and SFIV selected zero production parallel work. `identity` remains the partition default and ExplicitParallel opt-in. Streaming promotion, cross-source parallel sealing, child-local table/UP/tile policy, the remaining cross-source/Metal 4 portion of `R-VERIF-2.15`, the canonical resolver, and Metal 4 segmentation remain open. Detailed evidence and gates are routed through [`encode-scheduling/gap.md`](encode-scheduling/gap.md). |
| Render-provider policy registry (`R-BACK-42.1`–`R-BACK-42.7`) | ⚠️ | Stable providers, experimental candidates, diagnostics, retired selectors, implementation state, and activation state are now classified independently across renderer, producer replay, scheduling, submission, binding, FFP, and Present policy. | Add the selector-classification audit and complete the canonical scheduling resolver. Detailed status: [`render-provider/gap.md`](render-provider/gap.md). |
| Render-pass load/store action policy (`R-BACK-15.1`–`R-BACK-15.17`) | ⚠️ | `specs/backend/render-pass-actions/` (commit `ebd7bad`) adopted as the contract. **Landed (G+H batches, 2026-05-08/09):** `dxmt9_perf_counters` now emits `render_pass_load_action_*` / `_store_action_*` / `tile_preservation_bytes` (G1 `c3bd28b`, G3 `4b124aa`); `tests/native/backend/render_pass_actions_spec.cpp` filled with 8-case matrix (G2 `6a0ade4`, G4 `2da64ca`); `CommandQueue::touchedColorHandles_` set + API (H2 `4d77934`); depth look-ahead end-of-chunk + texture-sample (H1 `ba2ff2f`); color first-use DontCare-load + touched mark/invalidate (H3 `c9ba806`, R-BACK-15.4/5); B+C integration tests (H4 `a7a2aee`, R-BACK-15.4-7). **2026-07-19 GT2 correction:** the pass-opening proof now skips only compatible portable-path DrawRuns that remain inside the same Metal pass; texture-alias reads, exact hazards, attachment changes, and tile-FFP remain conservative. Native fixtures pin both the same-pass allow case and the blocking cases. In two full GT2 runs this changes depth next-clear proof coverage from `14` per run to `3,720-3,748`, and tile preservation from `229.65` to `121.15 MiB/present` (`-47.25%`) with normal output and zero GPU errors. **Still needed:** wild cross-frame correctness evidence for queue-local retention and the original performance gates (the GT2 depth Store reduction is about `46%`, below the `50%` target; SFIV completion-wait impact remains unmeasured). Source-local parallel children now share one coordinator-owned action ledger and complete it once after parent join; only Metal 4 segmented action ownership remains unimplemented and is routed through `encode-scheduling/gap.md`. |
| Argument-buffer hybrid Stage 2 (`R-BACK-12.22`–`R-BACK-12.26`) | ✅ | Stage 1 ✅; constants-only Stage 2 default-on + readback-validated (the 2026-05-10 regression is resolved — see end). **winemetal bridge surface landed 2026-05-10 (`182fc32`):** `WMTArgumentBuffersTier`, `WMTArgumentDescriptor`, `MTLDevice_argumentBuffersSupport`, `MTLDevice_newArgumentEncoder`, `MTLArgumentEncoder_*` (encodedLength/alignment/setArgumentBuffer/setBuffer/setTexture/setSamplerState), `MTL{Buffer,Texture,SamplerState}_gpuResourceID` for Tier-2 MTLResourceID encoding (11 funcs). **dxmt9-runtime adopter landed 2026-05-10:** capability gate (`Pool::argbufHybridEnabled_` cached once at `CommandQueue` init from `device.argumentBuffersSupport() >= Tier2 && supportsApple3()`); per-pass `selectArgbufHybridForPass` selector (Stage1 fallback when gate fails, no mid-pass switching); `ShaderVariantKey::argbufHybridMode` bit (Stage 1/Stage 2 PSOs hash to distinct cache entries, parallel to `tileFfpMode`); MSL prelude variant `makeShaderPreludeArgbufHybrid()` declaring `struct ArgbufLayout { constant Vs/Ps/FfpVs/FfpPs* + texture2d[8] + sampler[8] }` at `[[id(0..19)]]` for slot 30 binding; new `dxmt9_argbuf_hybrid` module owning `buildArgumentDescriptors()` (20-entry `WMTArgumentDescriptor` table for `MTLDevice::newArgumentEncoder`); counters `argbuf_hybrid_encoder_count` / `stage1_encoder_count` / `argbuf_hybrid_fallback_count` / `argbuf_hybrid_bytes_per_encoder` / `stage1_bytes_per_encoder` all wired in `startRenderPass`; native test `dxmt9-argbuf-hybrid-spec` covers capability gate, selector decision shape, variant-key bit independence from `tileFfpMode`, descriptor layout (4 + 8 + 8 entries at id 0..19), MSL prelude variant text. **MSL routing landed 2026-05-10 (`b9cfffb`):** `ShaderSourceContext::argbufHybridMode` flag propagated via `Cache::getOrBuildDrawPipelineForState` → FFP emitters (`makeFfpVertexSource` / `makeFfpPixelSource` / `makeFfpTilePixelSource`) and DXBC→MSL translator (`dxmt9_shader_metal_ir.cpp`) emit single `[[buffer(30)]] ArgbufLayout const* abuf` parameter + alias preamble (`constant VsConsts& vsConsts = *abuf->vsConsts;`, `texture2d<float> tex0 = abuf->textures[0];`, …) when bit is set; body MSL surface unchanged. Native test `dxmt9-argbuf-hybrid-msl-spec` (12 cases) covers Stage1/Stage2 emit symmetry + variant-key bit independence from `tileFfpMode`. **Per-encoder argbuf populator landed 2026-05-10 (`5aa7081`):** `dxmt9_argbuf_hybrid` extended with `ArgbufEncoderResource` (lazy-init on `CommandQueue` from `device.newArgumentEncoder(buildArgumentDescriptors(), 20)`), `PopulatedArgbuf`, `openArgbuf` (reserves storage via `CommandQueue::reserveTransientBuffer` keyed on chunk `seqId`), `populateConstantBuffers` / `populateResourceBindings` / `updateDirtyArgbufRegions`. `startRenderPass` opens argbuf in Stage 2 path, populates resource MTLResourceIDs, binds at `kArgbufHybridBindSlot=30` for vertex+fragment, bumps `argbuf_hybrid_bytes_per_encoder`. `encodeDraw` per-draw rewrites dirty cbuf entries via `updateDirtyArgbufRegions`. Native test `dxmt9-argbuf-populator-spec` covers ArgbufEncoderResource + `dirtyBytesEstimate` + PopulatedArgbuf default. **Stage 1 shadow drop landed 2026-05-10 (`ceb9583`)** ahead of `R-BACK-12.26` validation: encoder no longer issues slot 0/3 binds when `argbufHybridMode=true`; cbuf dirty bits cleared inside the argbuf populator branch; `bindFfpVsIfDirty` routes through new `pointFfpVsAtSlice` helper (argbuf [[id(1)]]) when in Stage 2 to handle FFP `preTransformed` viewport override. **✅ Regression RESOLVED (verified 2026-05-25):** the five formerly-failing shader-corpus tests (viewport_vs_triangle, viewport_nonzero_origin, half_pixel_solid_rect, vs_color_triangle, texture_2x2) all pass with Stage 2 constants-only hybrid **default-on** on Apple Silicon, and the full native suite is green — the Stage-1-shadow-drop read-path bugs were fixed and `R-BACK-12.26` readback equality holds for the constants-only path. The only remaining open argbuf work is the texture/sampler resource-array sub-lane, tracked in the next row. |
| Texture/sampler argbuf resource-array lane (`R-BACK-12.22`–`R-BACK-12.26`) | ✅ (opt-in) | Opt-in lane (`DXMT9_ARGBUF_RESOURCE_ARRAY`, default-OFF) wiring fragment-stage textures/samplers (FFP s0..s7) into the slot-30 argbuf as MSL `array<texture2d<float>,8> textures [[id(4)]]` / `array<sampler,8> samplers [[id(12)]]`, with `useResource(Read\|Sample)` residency for argbuf-pointed textures (heap-backed textures already covered by the encoder-open `useHeap` walk, `dxmt9_draw_encoder.mm:1130`). Cube/volume/stage≥8 draws correctly fall back to the direct Stage-1 lane. **Default constants-only Stage 2 hot path is unchanged** — this lane is gated off. **2026-05-25 ROOT CAUSE FOUND + FIXED:** the historical "texture corpus readback fault" was a **GPU page fault** (`kIOGPUCommandBufferCallbackErrorPageFault`), and the cause was the **sampler**, not the texture or the descriptor shape. dxmt9 created every `MTLSamplerState` without `MTLSamplerDescriptor.supportArgumentBuffers=YES` (the default direct-bind lane never needs it), so the sampler had no valid `gpuResourceID`; writing it into the argbuf via `setSamplerState` left `samplers[0]` pointing at garbage, and `tex0.sample(samp0, …)` faulted at dereference time. The Metal API validation layer reported no error (the encoding is structurally valid CPU-side), and two descriptor shapes (N×`arrayLength=0` vs one×`arrayLength=8`) page-faulted identically — both ruled out, isolating the sampler. Fix: set `WMTSamplerInfo.support_argument_buffers = shaders::argbufResourceArrayEnabled()` in `makeSampler` / `makeSamplerInfo` (`dxmt9_draw_encoder.mm`), gated on the opt-in lane so the default path is byte-identical. **Verification (Apple Silicon M1, apple7):** the previously-faulting `texture_2x2` and the full 90-test texture/sampler/cube/volume/mip corpus pass **both lane-ON and lane-OFF** (zero regressions); `dxmt9-argbuf-hybrid-spec` + `dxmt9-argbuf-hybrid-msl-spec` green. Remaining (optional) follow-up: per-draw argbuf-reopen is the safe floor — a "only reopen when a texture/sampler changed" optimisation and a microbenchmark proving argbuf patch + residency cost beats direct binding for target workloads are not yet done; the lane stays opt-in until that perf case is made. |
| Tile-shader FFP candidate (`R-BACK-13.1`–`R-BACK-13.8`) | ⛔ correctness-blocked | The Metal tile descriptor, MSL variant, two-stage base-colour draw plus tile dispatch, eligibility classifier, counters, and full-attachment diagnostic fixture are implemented. The full-screen fixture passes, but `dxmt9_tile_ffp_partial_rect_preserves_clear_readback` proves that the attachment-wide dispatch modifies uncovered clear pixels; alpha rejection also lacks the pre-draw destination needed to restore rejected samples; and the 2026-08-11 kernel-source audit (`R-BACK-13.8`) found the kernel derives its fog factor and alpha-test operand from destination attachment alpha with no per-fragment carrier from the base draw. Non-diagnostic `DXMT9_TILE_FFP=auto` therefore resolves to portable and `force` is diagnostic only. Promotion requires a bounded coverage/prior-colour representation, an explicit per-fragment fog/alpha carrier, and portable equality for partial coverage, overlapping draws, alpha rejection, and multiple draws in one pass before workload performance evidence. Historical implementation chronology moved to [Backend Log](log.md); provider status is in [render-provider gap](render-provider/gap.md). |
| `MTLHeap` small-resource pooling (`R-BACK-5.9`, `R-BACK-5.10`, `R-BACK-14.*`) | ⚠️ | D3D9 small-texture working set (lightmaps, decals, glyph atlases, particle sprites) currently hits direct `newTextureWithDescriptor` per resource with per-resource residency. **winemetal bridge surface landed 2026-05-10 (`cb7c7a4`):** `WMTHeapDescriptor` + `WMTHeapType` + storage/cache/hazard-tracking enums, `MTLDevice_newHeapWithDescriptor`, `MTLHeap_{makeBuffer,makeTexture,size,usedSize,currentAllocatedSize,setLabel}`, `MTL{Render,Blit,Compute}CommandEncoder_useHeap` (10 funcs). **dxmt9-runtime adopter landed 2026-05-10 (`8b0635f`):** new `dxmt9_heap_manager.{hpp,cpp}` module with three families (`PrivateTexture` / `SharedTextureUm` / `SharedBuffer`), `kHeapEligibilityFootprintBytes = 64 KB`, geometric grow `4 MB` → `256 MB` cap; `Pool::createBuffer/createTexture` route through `HeapManager` before direct allocation; `BufferRecord/TextureRecord` carry `isHeapBacked` + `WMT::Heap heap`; `useHeap` issued at every render/blit encoder open; `retireFreedHeaps` gated on `completedSeqId`; counters `heap_alloc_count`/`heap_bytes_allocated`/`heap_instance_count`/`heap_direct_fallback_count`/`heap_fragmentation_failure_count`/`heap_compaction_count`/`heap_alloc_failure_count`/`use_heap_calls`/`use_resource_calls` all wired. Native test `dxmt9-heap-pooling-spec` covers eligibility classification + lifetime. **Render-encoder useHeap dedup landed 2026-05-10 (`523b66e`):** `beginRenderPass` now walks bound resources (`hot.indexBuffer`, `hot.streamBuffers[]`, `hot.textures[]`) and calls `encoder.useHeap` only for heap-backed bindings via a small `std::array` linear-scan dedup — Metal driver no longer sees `useHeap` for unrelated heap instances. **W1 blit/initializer dedup landed 2026-05-10 (`473218c`):** same pattern applied to all 5 blit-encoder open sites in `dxmt9_blit_encoders.cpp` (`encodeReadback` / `encodeStretchRect` direct-blit / `encodeSurfaceCopy` direct-blit / `readbackSurface` x2 / `Pool::uploadTextureLevel` synchronous blit) and the deferred-upload flush in `Initializer::flushToWaitUnlocked`. `StagingCopy` extended with `destIsHeapBacked` / `destHeap` so the flush dedupes without a reverse handle lookup. `HeapManager::forEachHeapInstance` removed (no callers remain). Compute encoders are not constructed in dxmt9 today — no-op for that path. Still needed: workload regression evidence on FFP-heavy scenes that small-texture allocations land in heap families. |
| Pool×Usage → storage-mode unified-memory mapping (`R-BACK-5.7`, `R-BACK-5.8`) | ⚠️ | **Implementation landed 2026-05-10 (`6b79657`):** `toResourceOptions(pool, usage, hasUnifiedMemory)` matrix in `dxmt9_format_convert`; `Pool::hasUnifiedMemory_` cached once at queue init via `setHasUnifiedMemory`; resource records carry `needsStagingBlit` / `isManagedDiscrete`; `stageTextureUpload` short-circuits to direct `replaceRegion` on Apple Silicon MANAGED; `perf::countManagedTextureUploadBlit(bytes)` advances only on the discrete branch (Apple Silicon must keep counter at 0). Buffer create's discrete-MANAGED branch annotated as TODO follow-up. **C1 rename ring landed 2026-05-10 (`4a9a8f0`):** `BufferRecord` carries `isDynamicRename` + `renameActiveIndex` + `std::vector<BufferRenameRingEntry> renameRing`; `Pool::finalizeBufferMap` extended to take `WMT::Device + completedSeqId` so the rotation runs inline. New file-local `rotateDynamicRename` stamps the rotated-out entry's `lastUsedSeqId`, fast-paths idle-active, walks the ring for any other idle entry, and on no idle entry calls `device.newBuffer(info)` with `MTLStorageModeShared` and appends — never blocks GPU completion. Grow-only ring (capacity persists for the buffer's lifetime). Native test `dxmt9-dynamic-rename-ring-spec` covers create-time tagging, ring seeding, in-place idle reuse, growth on full in-flight, idle rotation, no-shrink invariant, non-DISCARD bypass. Still needed: workload regression evidence that MANAGED upload bandwidth is bypassed on M1+. |
| MANAGED buffer CPU shadow and backing versioning (`R-BACK-5.11`) | ⚠️ | MANAGED maps now use the CPU-authoritative shadow without a sequence wait. Writable unlock/upload selects the active backing when idle, another completed backing, or a fresh Shared allocation; every draw snapshots the concrete backing; reuse is gated by each backing's sequence; logical destruction keeps a monotonic aggregate watermark; partial locks publish the complete CPU shadow. `dxmt9-dynamic-rename-ring-spec` covers upload-time rotation, no-wait mapping, completed-only reuse, concrete snapshot marking, and destroy lifetime; the core COM spec pins full-shadow partial-lock upload. Runtime counters expose MANAGED upload bytes and in-place/reuse/fresh outcomes. **GT2 evidence complete (2026-07-19):** three valid frame-sampled runs (`managed-versioned-gt2-r1,r2,r4`) render correctly with zero GPU errors, `map_buffer_wait_ms=0`, queue-sequence wait `=0`, no map-wait publications, and median FPS `7.428 -> 7.812` (`+5.17%`); the invalid short `r3` is excluded. Still needed before closing: the pre-existing discrete-MANAGED buffer storage implementation. |
| Pipeline cache prewarming from `MTLBinaryArchive` (`R-BACK-3.7`, `R-BACK-3.8`, `R-BACK-4.8`) | ⚠️ | **Implementation landed 2026-05-10 (`fdadb82`):** new `dxmt9_archive_prewarm` module with `resolveMode()` (env `DXMT9_PREWARM=full|lazy|disabled`), `resolveArchivePath(device, mode)`, `run(device, path, mode)` executing the §6.1 failure-mode table with POSIX `flock(LOCK_SH\|LOCK_NB)` 100 ms bounded retry, magic-size + `.abi` stamp probes, rename-to-`.corrupt`/`.outdated` on mismatch, perf counters `prewarm_entries_loaded` / `prewarm_load_cpu_ns` / `prewarm_failure_{corrupt,schema,lock_busy,missing}` / `cold_compile_count_after_warm` / `archive_bytes`. `dxmt9_device` emits diagnostic log line. **C2/C3 (2026-05-10, `8fb69a5`):** build-default mode now branches on `NDEBUG` (release builds = `Full`, debug = `Lazy`); env `DXMT9_PREWARM` continues to override. NSError-domain routing landed: new `WMT::Error::code()` / `domain()` accessors + `MTLBinaryArchive` ctor probe inside the shared-flock scope inspects `NSError.code` and maps `MTLBinaryArchiveErrorInvalidFile (1)` → corrupt and `UnexpectedElement (2)` → schema; pre-load magic-size + `.abi` stamp probes retained as fallback for older Metal that nil-out without setting a domain code. Still needed: workload evidence that `coldCompileCountAfterWarm` drops after warm prewarm. |

**2026-07-20 Stage 2b default update:** constants-only Stage 2 now binds cbufs
directly at slots `0`/`3` by default; explicit
`DXMT9_ARGBUF_DIRECT_CBUF=0` retains the slot-30 table rollback. Same-build
GT1/GT2/GT3/SFIV ABBA evidence removes `12.6-32.6%` encode CPU with clean
visuals/errors. Native regressions pin PSO/resource-array dominance,
payload-source `A -> B -> A`, the empty-payload sentinel, and default/opt-out
policy. Resource-array mode continues to suppress Stage 2b and use its table.

**The backend layer is functionally broad, but the newly specified
data-oriented replay boundary still needs an explicit audit and unit-test split.**

---
