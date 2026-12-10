# dxmt9 Environment Variables — Perf counters

Part of the [`environment_variables.rules.md`](environment_variables.rules.md)
index (counter system, per-frame snapshot, and 3DMark05 GT1 perf-probe knobs).
A flag is "set" when its value is a non-empty string that is not `0`, unless
documented otherwise. See the index for global notes, and
[GT1 probe workflow](../skills/gputrace/references/gt1-probes.md) for the 3DMark05 GT1
perf-probe toolkit.

## Perf counters

The bounded `DXMT9_CPU_SUPPLY_TRACE` records native thread CPU/monotonic clocks
and queue lifecycle markers. Analyze with
`scripts/run_python.sh scripts/tools/analyze_app_queue_waits.py TRACE` or
`scripts/tools/analyze_queue_submit.py TRACE`.

| Var | Purpose | Default |
|---|---|---|
| `DXMT9_QUERY_COVERED_PENDING` | Experimental read-mostly backend polling. A bound eager receipt with a previously validated/woken FLUSH prefix and successfully completed initializer prefix may return Pending using conservative atomic observations, without the large queue mutex. New coverage, markers, initializer-only receipts, terminal/invalid cases and every possible success keep the authoritative locked path. Default OFF pending observer-OFF wild qualification. Backend census now includes `covered_pending` and `slow` totals; fast timing excludes the preceding atomic predicate. | `0` |
| `DXMT9_QUERY_BACKEND_OBSERVER` | Independent cold `pollQueryFence` observer. `counts` records results and submission decisions; `1` adds one-in-64 elapsed timing for queue-mutex acquisition, progress/classification, deferred-marker work, request setup, pending-completion-mutex acquisition, decision, wake and exit. Existing-target vs already-submitted decisions are read under the existing mutex; submitted takes diagnostic precedence if both apply. Reports fixed-size totals and sampled maxima, at most 64 periodic plus final. Classification reads existing fields under their existing lock; no extra runtime lock, completion poll, wake, submit or wait is performed. Aggregation occurs after runtime mutex release. Deferred-marker paths may release/reacquire the queue mutex, so post-acquisition residence is not universally lock hold. OFF compiles phase hooks out behind cached mode gates. Samples are elapsed, not CPU or removable time; do not scale sums to whole-run costs. Independent of receipt/legacy observers. | `0` |
| `DXMT9_QUERY_RECEIPT_OBSERVER` | Cold immutable receipt-attempt census at Info level. `counts` collects calls, FLUSH, route/fallback reason, immutable snapshot kind (unknown before qualification), and S_OK/S_FALSE/error/fallback; `1` additionally times one in 64 attempts. Sampled disjoint elapsed phases: admission capture, captured-raw replay wait, ledger/snapshot acquisition+copy, backend poll, final checks. No PE crossing or fallback global-drain time is included. Snapshot time is not a mutex-wait-only measurement; backend S_FALSE is not proof of GPU saturation. Fixed storage, at most 64 periodic reports plus final; enabled aggregation uses a mutex after normal polling, whose cost is excluded from reported phases. OFF performs one cached mode check and no observer state/clock/TLS/lock work. Timings are sampled elapsed intervals, not thread CPU or directly scalable totals; diagnostic FPS is not baseline FPS. Independent of `DXMT9_QUERY_OBSERVER`, whose rows still cover fallback only. | `0` |
| `DXMT9_METAL_OCCLUSION` | Bounded real GPU visibility candidate. BEGIN/END freeze immutable query membership at ordinary source boundaries; independent per-pass visibility contributions accumulate only after originating command-buffer success. Overlap/reissue/reset/release retain distinct result owners. Always uses actual END fences, even with async-policy override OFF. | `0` |
| `DXMT9_QUERY_OBSERVER` | Cold bounded query evidence at Info level: core query kind (`0` event, `1` occlusion, `2` timestamp, `3` disjoint, `4` frequency), identity-qualified query/issue/reset epoch, flags/HRESULT, logical core sequence, authoritative backend fence (including initializer prefix and deferred marker owner), ordinary and initializer waterlines, and the END-return → actual publication → actual CB submit → successful completion timeline. Joined summaries retain first/last pending and S_OK poll times, poll counts and result bytes only after explicit completion; missing stages remain explicit. A fixed 128-summary store and recent 128-row evidence ring report evictions/drop totals; at most 128 Issue + 384 poll event lines, 64 periodic five-row summaries and a final summary. Periodic trigger is 4,096 polls. One initialization line establishes logger lifetime before the final-report owner. Legacy fences are explicitly non-authoritative. Observer-off reads no clock, constructs no report, and takes no diagnostic lock. Diagnostic FPS is not baseline FPS. | `0` |
| `DXMT9_QUERY_OBSERVER_SKIP_ENDS` | With `DXMT9_QUERY_OBSERVER=1`, skip this many initial END rows from the joined summary store while continuing to retain bounded publication/submit/completion evidence and report the skipped total. Positive decimal only; unset, malformed and `0` retain every END. | `0` |
| `DXMT9_QUERY_OBSERVER_END_STRIDE` | With the query observer enabled, retain one END every N after the initial skip, spreading the fixed 128-row store over a longer interval. Unset/zero/malformed use 1. Skipped count includes stride omissions. Immutable receipt results join the same queue/query/issue/epoch without global drain or mutable Query reads. At most one live timing row per retained END is emitted at first S_OK so abnormal exit does not lose all evidence; missing stages remain explicit. This is query sampling, not a frame-aligned tail trace; report missing joins and store saturation. | `1` |
| `DXMT9_ASYNC_QUERY_FENCES` | R-CORE-11.5(a–c) query completion. END publishes the ordinary writer and initializer uploads, retaining actual queue incarnation/prefix plus initializer receipt; pending FLUSH requests sticky submission and returns S_FALSE without a GPU-completion wait. Explicit `0` or empty selects the synchronous reference path. | `1` |
| `DXMT9_PERF_UNIFORM_DEPENDENCY_PROBE` | Opt-in exact-value comparison of matrices/material/lights/texture transforms/clip values at binding-agnostic batch full-uniform rebuilds. Reports builds, valid prior payloads and bit-equal group counts at exit; excludes Light padding. Independent of global perf; disabled path is one cached gate with no copy/storage/atomics. Not all snapshot paths and never reuse authority. Disable for timing and bind the environment in receipts. | `0` |
| `DXMT9_PERF_STATEBLOCK_CACHE_EFFECT_OBSERVER` | Opt-in bounded classification of binding-agnostic snapshot-cache misses whose invalidation reason includes StateBlock. After the normal rebuild, compares the prior/current canonical shader layout, cleared key, uniform generation, uniform payload hash, and resource identity; reports same-canonical versus changed plus per-dimension counters. **Same-canonical deliberately ignores uniform-generation-only churn**; a changed payload/layout/key/resource is changed. It never changes cache validity, reuse, or invalidation. The disabled path is one cached gate with no snapshot copy, hash, clock, or counter work. Use only for no-gputrace attribution probes. | `0` |
| `DXMT_PERF_COUNTERS` | Enable `[dxmt9-perf]` counter line at exit | `0` |
| `DXMT9_CPU_SUPPLY_TRACE` | Opt-in output path, or exact `perfetto` for native-only detail, for the bounded CPU supply transcript; use `DXMT_PERF_COUNTERS=1`. Captures native thread CPU/monotonic clocks, import scopes, publication/encode and CB commit. | unset |
| `DXMT9_WAIT_TRACE` | Opt-in new output path, or exact `perfetto` for native-only detail, for identity-qualified receipt/resource replay waits and slow backend query queue acquisition. Requires `DXMT_PERF_COUNTERS=1`. | unset |
| `DXMT9_WAIT_TRACE_FIRST_PRESENT` / `DXMT9_WAIT_TRACE_LAST_PRESENT` | Inclusive process-global encoded-Present bounds. Positive integers below one million; malformed values use defaults. Last must be at least first. Does not itself enable tracing. | `1750` / `2100` |
| `DXMT9_WAIT_TRACE_MUTEX_MIN_US` | Minimum elapsed mutex acquisition to retain a mutex-only row. Positive integer below one million; CV-entry rows are retained regardless of duration. Not a contention classifier. | `50` |
| `DXMT9_CPU_SUPPLY_TRACE_FIRST_PRESENT` / `DXMT9_CPU_SUPPLY_TRACE_LAST_PRESENT` | Inclusive process-global encoded-Present window for the supply trace. Positive integers below one million; malformed values use defaults. Last must exceed first. Does not itself enable tracing. | `300` / `600` |
| `DXMT9_PERF_UNIFORM_HASH_OBSERVER_MODE` | Diagnostic ablation inside the D3D9 snapshot uniform-hash parent (`full`, `counts`, `parent`). Inert unless snapshot perf recording and `DXMT_PERF_COUNTERS` are enabled; read once. | `full` |
| `DXMT9_PERF_PSO_CACHE_DIAGNOSTICS` | Opt-in PSO-cache lookup/source-generation/source-library/slot-publication, bounded final-key cardinality, and pre-source VS/PS/clip/layout/declaration/stream-binding/FVF/depth/stencil identity decomposition. Requires `DXMT_PERF_COUNTERS=1`; disabled path performs only a cached gate and never allocates or reads key payloads | `0` |
| `DXMT_PERF_COUNTERS_PERIODIC_PRESENTS` | Emit counters every N presents (numeric) | `0` |
| `DXMT9_PERF_PROCESS_MEMORY_PRESENTS` | Opt-in low-frequency process-memory observer interval in encoded Presents; requires `DXMT_PERF_COUNTERS=1`. Positive decimal N samples Mach task RSS (`resident_size`), VM (`virtual_size`), physical footprint, and a flattened 64-bit VM-map walk clipped to `[0,4 GiB)` for mapped bytes and largest free gap. Results feed cumulative latest/peak counters; query failures are counted. Unset, malformed and `0` perform no Mach query, map walk, clock read, allocation, or counter write. Diagnostic only; never a promotion claim by itself. | `0` |
| `DXMT9_PERF_COPY_MATERIALIZATION_LEDGER` | Opt-in bounded production ledger for actual byte copies versus semantic materialization events. Emits cumulative **binary-qualified** (`binary=pe owner=pe` and `binary=unix owner=unix`) class rows every 60 successfully published Presents, with one final non-full-interval report at device/queue destruction. | `0` |
| `DXMT9_PERF_FRAME_SAMPLING` | Per-frame counter delta snapshots | `0` |
| `DXMT9_PERF_UPLOAD_ARENA_LOCK_SPLIT` | Opt-in native-TID-qualified acquisition-wait and hold timing for `DeviceImpl::uploadBufferData/Range` queue mutexes and buffer HandleArena `update/updateMany/inspect/reclaimCompleted`. Emits cumulative `[dxmt9-upload-arena-lock]` rows at Info level every 60 process-global submitPresent calls. | `0` |
| `DXMT9_PERF_BATCH_MISS_SEMANTIC_REUSE_PROBE` | Heavy opt-in D3D9 snapshot-cache batch-miss opportunity probe. On each binding-agnostic batch miss, hashes the cleared `FlatDrawStateKey` and exact-compares it against the previous eight miss keys, counting hit/miss and reuse distance. | `0` |
| `DXMT9_PERF_BATCH_MISS_SHADER_HASH_MEMO_PROBE` | Heavy opt-in D3D9 snapshot-cache batch-miss shader-constant hash memo opportunity probe. On each binding-agnostic batch miss, checks whether a currently rebuilt VS/PS constant hash has appeared in the small per-stage `(constant generation, usage)` memo ring, then records probe/hit/miss/store counters. | `0` |
| `DXMT9_PERF_VS_CONST_SETTER_RANGE` | Heavy opt-in PE-side companion to constant setter attribution. Aggregates `SetVertexShaderConstantF` app-call ranges and the flushed VS float constant records by current VS/PS shader hash, start, and count, emitting bounded `[dxmt9-perf-vs-const-setter-range]` lines at present/destructor. | `0` |
| `DXMT_3DMARK05_DUMP_FRAMEGRAPH_DAG` | 3DMark05 perf wrapper default for `--dump-framegraph-dag`; writes renderer DAG dumps under `traces/<run-id>/analysis/dag` and runs `summarize_framegraph_dag.py` after the run when JSON files exist | `0` |
| `DXMT_3DMARK05_DUMP_FRAMEGRAPH_DAG_FRAME` | Wrapper default for `--framegraph-dag-frame`; forwarded as `DXMT9_RENDERER_DUMP_DAG_FRAME`. If unset and DAG dumping is enabled, the wrapper scopes it to `--frame` to avoid unbounded 3DMark05 dumps | derived |
| `DXMT_3DMARK05_DUMP_FRAMEGRAPH_DAG_FRAME_RADIUS` | Wrapper default for `--framegraph-dag-frame-radius`; forwarded as `DXMT9_RENDERER_DUMP_DAG_FRAME_RADIUS` | `0` |
| `DXMT_3DMARK05_DUMP_FRAMEGRAPH_DAG_FORMATS` | Wrapper default for `--framegraph-dag-formats`; forwarded as `DXMT9_RENDERER_DUMP_DAG_FORMATS`. Keep `json` in the list if the wrapper post-run summary is desired | `json,mermaid` |
| `DXMT_3DMARK05_DUMP_FRAMEGRAPH_DAG_OPTIMIZE` | Wrapper default for `--framegraph-dag-optimize`; forwarded as analysis-only `DXMT9_RENDERER_DUMP_DAG_OPTIMIZE` such as `passcoalesce` | unset |
| `DXMT_3DMARK05_DUMP_FRAMEGRAPH_DAG_DRAWS` | Wrapper default for `--framegraph-dag-draws`; forwarded as `DXMT9_RENDERER_DUMP_DAG_DRAWS=1` when nonzero | `0` |
| `DXMT_3DMARK05_REQUIRE_UNLOCKED` | 3DMark05 launcher guard: fail early when macOS reports `CGSSessionScreenIsLocked=Yes`, avoiding false black/factory-only perf captures. Set to `0` only for deliberate locked-session experiments | `1` |
| `DXMT_3DMARK05_LANE` | Canonical reusable 3DMark05 selection: `gt1`, `gt2`, `gt3`, `graphics`, `cpu1`, `cpu2`, `cpu`, `score`, `feature`, `batch`, or `all`. The launcher appends the standard headless flags and records the resolved identity in `result.json:benchmark_lane` | `gt1` |
| `DXMT_3DMARK05_ARGS` | Complete raw 3DMark05 argument override. When non-empty it takes precedence over `DXMT_3DMARK05_LANE`, receives no automatic headless suffix, and is recorded as lane `custom` | unset |
| `DXMT_3DMARK05_PREFIX` | Direct 3DMark05 launcher prefix override. `run_3dmark05_perf_probe.sh` sets this to `experiments/prefixs/app-d3d9-3dmark05` so standard probes use the catalogue app prefix even if the optional `app-d3d9-3dmark05-verify` prefix was cleaned up | launcher default: verify prefix |
| `DXMT_3DMARK05_RESULT_FILE` | Append a 3DMark05 result-file argument such as `dxmt9_gt1.3dr` after the selected command-line tests. An explicit value is preserved; when unset for a catalogue run, `run_experiment.py` injects a unique basename and records/copies any created or modified regular `.3dr` in `result.json:benchmark_result_files` and `<output>/benchmark-results/` | catalogue: automatic unique basename; direct: unset |
| `DXMT_3DMARK05_PROBE_TIMEOUT` | Default runner timeout for `run_3dmark05_perf_probe.sh`; when unset the wrapper uses `420s` with gputrace and `120s` with `--no-gputrace`, passes that value to `run_experiment.py --timeout`, and rejects disabled/zero timeouts because 3DMark05 may hang on the final frame | derived |
| `DXMT_3DMARK05_PROBE_TIMEOUT_SLACK` | Extra seconds added to the perf wrapper's top-level watchdog beyond `DXMT_3DMARK05_PROBE_TIMEOUT` / `--timeout` plus the effective capture delay. The watchdog runs the whole `caffeinate run_experiment.py ...` command in a fresh process group and terminates it if the catalogue runner does not return after its own timeout/finalization window | `45` |
| `DXMT_3DMARK05_KEEP_FRONTMOST` | Wrapper default for `run_3dmark05_perf_probe.sh --keep-frontmost`. When set, the wrapper periodically asks System Events to make the 3DMark05 process frontmost while the supervised probe runs. Use only for no-gputrace A/B runs where losing focus changes scene progress, present count, or frame-sampling FPS | `0` |
| `DXMT_3DMARK05_KEEP_FRONTMOST_INTERVAL_SEC` | Poll interval for `DXMT_3DMARK05_KEEP_FRONTMOST` / `--keep-frontmost-interval-sec`. Positive numeric seconds | `1` |
| `DXMT_3DMARK05_KEEP_FRONTMOST_PROCESS` | Process name targeted by the keep-frontmost loop. Keep this at `3DMark05.exe` unless a local Wine build exposes a different visible process name | `3DMark05.exe` |
| `DXMT_3DMARK05_SET_MTL_CAPTURE_ENABLED` | Opt back into adding `MTL_CAPTURE_ENABLED=1` for 3DMark05 perf-probe gputrace runs. Keep unset for normal probes because `MTL_CAPTURE_ENABLED=1` alone has reproduced black-screen startup with draw/present counters at zero | `0` |
| `DXMT_3DMARK05_METAL_CAPTURE_DESTINATION` | Forwarded to `DXMT_METAL_CAPTURE_DESTINATION` by the 3DMark05 perf wrapper; wrapper flag `--metal-capture-destination` / `--xcode-developer-tools-capture` can set it per run. Use `developerTools` only for an attached-Xcode, normal-start diagnostic after preflighting that Xcode can attach to the real Wine child and choosing a target frame the run will reach. It does not write `frame<N>.gputrace` directly, so the wrapper proves `destination=1` start/stop log lines instead of requiring a file. Otherwise default file `.gputrace` capture remains `gpuTraceDocument` | unset |
| `DXMT_3DMARK05_ALLOW_NO_FILE_CAPTURE_LAYER` | Disable the wrapper's file `.gputrace` capture-layer preflight. Use only when intentionally collecting a late `Capture layer is not inserted` failure; normal file capture runs should fail before launch if the Wine child lacks `MetalCaptureEnabled` and neither `DXMT_3DMARK05_SET_MTL_CAPTURE_ENABLED` nor an explicit `MTL_CAPTURE_ENABLED` / `METAL_CAPTURE_ENABLED` env is set | `0` |
| `DXMT_3DMARK05_REQUIRE_XCODE_ATTACH_PREFLIGHT` | Require `run_3dmark05_perf_probe.sh` to query Xcode's Debug attach menu before launching a `developerTools` capture run. Equivalent to wrapper `--require-xcode-attach-preflight`; fails before launch when attach-by-PID is disabled and the process list is stuck at `Getting Process List...` | `0` |
| `DXMT_3DMARK05_OSASCRIPT_BIN` | Override the `osascript` binary used by the wrapper's Xcode attach preflight. Intended for tests or explicit local diagnostics; normal runs use `/usr/bin/osascript` via PATH | `osascript` |
| `DXMT_3DMARK05_DEVTOOLS_SECURITY_BIN` | Override the `DevToolsSecurity` binary used by the wrapper's Xcode attach preflight. Intended for tests or explicit local diagnostics; normal runs use `/usr/sbin/DevToolsSecurity` and fail early when Developer Mode is disabled | `/usr/sbin/DevToolsSecurity` |
| `DXMT_3DMARK05_DIRECT_TIMEOUT` | Timeout used by `scripts/run_apps/run_app-d3d9-3dmark05-verify_direct.sh` for manual direct-prefix runs. The wrapper kills the process group on timeout so a final-frame hang does not require manual cleanup | `120` |
| `DXMT_3DMARK05_DIRECT_DRY_RUN` | Print the direct 3DMark05 wrapper timeout and launcher command without starting Wine | `0` |
| `DXMT_3DMARK05_LAUNCHER_TIMEOUT` | Direct-shell fallback timeout used by `experiments/launchers/app-d3d9-3dmark05.sh` only when it is not already supervised by `run_experiment.py` or the direct wrapper. Set a positive value for longer manual suites; disabled/zero values are rejected | `120` |
| `DXMT_3DMARK05_ALLOW_UNSUPERVISED` | Bypass the 3DMark05 launcher's direct-shell fallback timeout. Use only when another documented supervisor owns process lifetime | `0` |
| `DXMT_3DMARK05_KILL_SERVER_ON_EXIT` | Direct 3DMark05 launcher cleanup: kill the app prefix wineserver on normal exit or TERM/INT so timeout-finalized runs do not leave a detached 3DMark05 process alive | `1` |
| `DXMT_3DMARK05_MIN_TRACE_FREE_MB` | `run_3dmark05_perf_probe.sh` free-space guard before launching Wine/gputrace; defaults to `2048` with gputrace and `256` with `--no-gputrace` | derived |
| `DXMT_3DMARK05_CLASS_PROXY_TOP` | Default top-N indexed state/class proxy rows emitted by `finalize_3dmark05_perf_probe.sh` after Xcode/dxmt joining; use it to bound `frame<N>-indexed-state-class-xcode-proxy.{md,csv}` | `12` |
| `DXMT_3DMARK05_MAX_TOP_UNEXPLAINED_BUFFER_WRITE_RATIO` | Default for the Xcode comparison gate `--max-top-unexplained-buffer-write-ratio`, failing candidates whose top encoder buffer-write traffic remains mostly unexplained by dxmt CPU-side writers | unset |
| `DXMT_3DMARK05_MAX_CONST_UPLOAD_BREAK_COUNT_RATIO` | Default for the run-level comparison gate `--max-const-upload-break-count-ratio`, failing sparse/coalesced constant-upload candidates that reduce bytes by creating too many const-upload draw-run breaks | unset |
| `DXMT_3DMARK05_SYSTEM_TRACE_CPU_PRODUCER_THREAD_REGEX` | Default for `run_3dmark05_system_trace_sidecar.sh --cpu-producer-thread-regex`; when set, the xctrace CPU summary verdict treats the matching thread as the P4 producer instead of auto-selecting the highest-weight target-process thread | unset |
| `DXMT_3DMARK05_SYSTEM_TRACE_CPU_PRODUCER_FROM_PE_LOG` | Default for `run_3dmark05_system_trace_sidecar.sh --cpu-producer-from-pe-log`; forces PE recorder stats/log info when no explicit regex is set, passes the wrapped probe's `3dmark05-direct.log` to the CPU summarizer, and lets it prefer unix-side `unix_commit_chunk_entry native_tid=0x...` selectors before falling back to PE `pe_present_* thread_id=0x...` selectors. PE ids are Win32 thread ids, so a PE-source `producer-thread-not-found` verdict means native Mach/pthread mapping is still needed | `0` |
| `DXMT_3DMARK05_SYSTEM_TRACE_MIN_FREE_MB` | Free-space guard for `run_3dmark05_system_trace_sidecar.sh` before launching xctrace. Defaults to `4096` because a 10s all-processes 3DMark05 Metal System Trace has failed during Instruments trim with about `2.4GiB` free. Set `0` only for deliberate partial-run risk; dry-runs print a warning instead of failing | `4096` |

### Ordered session-release trace

With `DXMT9_CPU_SUPPLY_DRAW_SPLIT`, five sequential `DrawRunPhase` milestones
add uniform/setup, flush-blit/hazard setup, pass entry, UP setup and binding-plan
setup attribution inside each selected valid DrawRun. The analyzer subtracts
nested encodeDraw from the remaining loop, not from the preparation phases.
Pass entry includes exact hazard decisions and any encoder transition; the
setup phase is not a complete hazard-cost measure. Missing milestones in old
traces are unknown; partial/duplicate/out-of-order milestones are rejected.
Skipped invalid commands remain unclassified. These extra clocks are diagnostic
overhead, not a new runtime policy or a calibrated product-cost measurement.

`DXMT9_CPU_SUPPLY_TRACE` also observes ordered release post, raw/policy/queue
identity, Encode action begin, acknowledgement and caller return. Existing
window/capacity/overflow rules apply. `scripts/tools/analyze_session_release.py`
pairs release-state owner and event ordinal, retains unique queue identity, and
separates post-to-action, action-to-ack and ack-to-return wall time, plus
same-thread posting/Encode CPU. It excludes terminal, consumer-only, stopped
and boundary-clipped groups and rejects incomplete interior caller groups.
Internal Encode producer-wait/cap releases have no synchronous posting endpoint.
Consecutive retained ClosePass requests with the same sequence are a diagnostic
population, **not** an epoch/pass-state witness permitting synchronization removal.
No queue acquisition, writer commit, full-ring wait or subsequent SubmitAndWait
GPU wait is included. Clocks run under the queue lock and perturb scheduling;
this trace is not observer-OFF FPS evidence. No additional runtime knob.


`DXMT9_QUERY_POLL_RECEIPTS` is retired and ignored, including `=0`.
Immutable query replay receipts are unconditional production policy after
H323/R648 and the user's visual confirmation. Missing or unsupported receipts
still use the required global-drain compatibility path; this is not an opt-out.
Matched performance and broader fault evidence remain open in the query gaps.

`DXMT9_PERF_DRAW_PACKET_ACTUAL_CHANGE` is **not honored by the current HEAD**.
It compared a draw packet's declared state bits against the unix-side
`DeviceState` and bucketed actual-changing versus redundant deltas. The whole
premise was the fat `D9CDrawPrimitivePacket`, which the PE legacy-record removal
deleted: there is no packet delta to compare any more, only sparse canonical
sections that carry exactly what the producer decided to emit. Removed together with its
`drawPacketActualChangeMask` implementation, every `draw_packet_*` counter it
fed, and the wrapper's `--probe-draw-packet-actual-change` flag;
`summarize_3dmark05_perf.py` keeps its tolerant rows so historical `result.json`
files still parse.

Deleting the writer left the counters behind at first -- eighteen `draw_packet_*`
fields with live `kCounterTable` rows and nothing writing them, reporting `0` on
every `[dxmt9-perf]` line. Neither existing audit could see it: the table audit
passed because the rows were present, and the callsite audit had nothing to check
because the `count*()` declaration had gone with the function. A sweep for the
same shape found **165** such fields in total, most of them orphaned when the
legacy replay path was deleted (`commitChunkReplay*Record*`,
`commitChunkDrawDelta*`, and the retired command-chunk fields). All are gone, and
`scripts/check/audit_perf_counter_table.py` now checks the second direction --
a field with a table row that no writer anywhere names -- so the shape cannot
come back. A counter stuck at zero is worse than a missing one: it reads as
*measured and negligible* rather than *not measured*. Do not schedule new
runs with this env unless an equivalent sparse-section diagnostic is
intentionally written, and update this file in the same change.

## Perfetto analysis surface

During an active trace, `DXMT9_PERF_FRAME_SAMPLING` projects the complete existing
`CounterSnapshot` to Perfetto/SQLite, retaining the five original overview tracks.
Counters are frame deltas; last GPU resource/PSO identifiers are exact latest-value
annotations. Regressing counters clamp to zero and increment `regressed_fields`.
This subset does not include every process counter or histogram. Existing output
remains compatible. Encoded Present snapshots are not display timestamps, and
historical `*CpuNs` elapsed timers are not native thread CPU. A zero in a gated
detail field is not proof that the corresponding work was measured.

`DXMT9_QUERY_BACKEND_OBSERVER` and `DXMT9_QUERY_RECEIPT_OBSERVER` share their
existing locked totals with the wait category on the first call and existing
periodic/final reports. Native `observer_mode=1` means counts-only; `2` means
timing enabled with `timing_stride=64`. Totals cover process-lifetime observations,
not only the trace window. A short late-starting trace may contain no report.

`DXMT9_COMPAT_APPEND_DIAGNOSTICS` shares acquired snapshots with the encode
category when a snapshot consumer runs. Enabled frame reports also pull that
snapshot when append diagnostics are enabled. Native mode 1/2 retains parent/
fine-phase selection. Values are cumulative, not frame deltas; nested phases
must not be summed as exclusive time. No per-append trace events are added.

Traced catalogue attempts automatically normalize selected CPU supply/wait
files into the companion SQLite store, retaining detailed state and native CPU
values. Workload log statistics remain queryable by source line when no clock
is available. Legacy frame-window, decimation and observer switches retain their
meaning; a shared output does not reduce their measurement overhead.

## Shared trace consumers

When an integrated trace is collecting, existing CPU supply and wait collectors
project their acquired values to native counter tracks without repeating CPU
queries or waits. Their existing environment gates, detail selection, Present
windows and compatibility files remain authoritative. The default overview does
not turn either detailed collector on. Wait counters are elapsed acquisition/body
values observed at completion, not pure sleep or thread CPU.

DXMT9_PERF_ENCODER_GPU_TIME and encoder-stage tracing share the supplied Metal
attachment and cached timestamp pair when both select the same render pass.
Legacy-only retains bulk resolve; shared capture resolves per pair. SDK-off does
not require Perfetto. See [shared acquisition](../../specs/experiments/harness/tracing/shared-acquisition.md).
