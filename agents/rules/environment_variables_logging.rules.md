# dxmt9 Environment Variables — Logging / Tracing

Part of the [`environment_variables.rules.md`](environment_variables.rules.md)
index (log level, log path, trace switches). A flag is "set" when its value is
a non-empty string that is not `0`, unless documented otherwise. See the index
for global notes.

## Logging / Tracing

| Var | Purpose | Default |
|---|---|---|
| `DXMT9_LOG_LEVEL` | `Error` / `Warn` / `Info` / `Debug` / `Trace` | `Warn` |
| `DXMT9_LOG_PATH` | Redirect log to file | stderr |
| `DXMT9_CONFIG_FILE` | Explicit path to `dxmt9.conf` (overrides `<exe-dir>/dxmt9.conf`) | `<exe-dir>/dxmt9.conf` |
| `DXMT9_CONFIG` | Inline semicolon-separated `key=value` runtime configuration overrides parsed at Tier 2 precedence (see `docs/configuration.md`) | unset |
| `DXMT9_TRACE_FILE` | Trace output file | unset |
| `DXMT9_TRACE_RENDER` | Trace render encoder | unset |
| `DXMT9_TRACE_QUEUE` / `DXMT9_TRACE_QUEUE_FROM` | Trace queue events | unset |
| `DXMT9_TRACE_TEXTURE_HANDLE` | Trace per-handle texture events | unset |
| `DXMT9_TRACE_BUFFER_HANDLE` | Trace per-handle buffer events | unset |
| `DXMT9_TRACE_PIPELINE_BUILD` | Log draw pipeline build stages and disable speculative prefetch suppression when debugging PSO compilation | `0` |
| `DXMT9_BRIDGE_VERBOSE` | Log rejected or suspicious winemetal bridge handles | `0` |
| `DXMT9_BRIDGE_TRACE_CALLS` | Log the first N winemetal PE→unix bridge calls with opcode names, status, and duration | `0` |

## Native Perfetto Capture

| Variable | Meaning |
|---|---|
| `DXMT9_TRACE_CONFIG` | Absolute path to the immutable `dxmt9.trace.request.v1` request written by the catalogue runner. Requires an explicit `-Ddxmt9_perfetto=true` unix build; absent means no session or SDK initialization. |
| `DXMT9_TRACE_RECEIPT` | Runner-selected receipt destination, bound to the frozen request. A missing or incomplete receipt fails the requested tracing gate independently of workload status. |
| `DXMT9_TRACE_PE` | Exact value `1` enables bounded PE chunk-boundary batches with QPC and creation identities. The runner sets this only for explicitly requested PE coverage. Disabled paths do not read clocks or cross the bridge. |

Use `run_experiment.py run <app-id> --trace --trace-dry-run`
to inspect the resolved window and paths. GPU/PE clocks retain their source
identity until calibration qualifies alignment. See
[`specs/tracing/spec.md`](../../specs/tracing/spec.md).

The default overview emits bounded queue-depth counters without enabling
`DXMT9_TRACE_QUEUE` text output. Explicit queue/progress logs remain available
for hang diagnostics. Traced experiment attempts index legacy CPU/wait files
and structured workload-log fields in `observations.sqlite`; see the
[capture and SQL workflow](../skills/cputrace/references/perfetto.md).
